#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"
#include "stm32c0xx_hal.h"
#include <stdio.h>

#define configUSE_PREEMPTION 1
#define configUSE_IDLE_HOOK 0
#define configUSE_TICK_HOOK 0
#define configCPU_CLOCK_HZ (SystemCoreClock)
#define configTICK_RATE_HZ ((TickType_t)1000)
#define configMAX_PRIORITIES 5
#define configMINIMAL_STACK_SIZE ((unsigned short)128)
#define configTOTAL_HEAP_SIZE ((size_t)(8 * 1024))
#define configUSE_16_BIT_TICKS 0
#define configUSE_MUTEXES 1

/* CONFIGURATION */
#define NB_ZONES           2
#define PERIODE_CAPTEURS   5000      // ms : lecture toutes les 5 s
#define PERIODE_SEUIL      1000      // ms : lecture du potentiomètre de seuil
#define DUREE_VANNE_MS     10000     // ms : durée d'ouverture (configurable)
#define SEUIL_DEFAUT       50        // % : seuil initial, ajusté par le potentiomètre

#define VANNE1_PIN   GPIO_PIN_5      // LED zone 1 : PA5
#define VANNE2_PIN   GPIO_PIN_6      // LED zone 2 : PA6
static const uint16_t pinVanne[NB_ZONES] = { VANNE1_PIN, VANNE2_PIN };

#define BTN_PORT     GPIOA           // bouton d'urgence : D10 = PA7
#define BTN_PIN      GPIO_PIN_7
#define LEDR_PORT    GPIOC           // LED rouge d'urgence : D8 = PC7
#define LEDR_PIN     GPIO_PIN_7


UART_HandleTypeDef huart2;
ADC_HandleTypeDef  hadc1;

SemaphoreHandle_t mtxSeuil;          // mutex : protège la variable 'seuil'
SemaphoreHandle_t mtxAdc;            // mutex : protège l'accès à l'ADC (partagé)
SemaphoreHandle_t mtxUart;           // mutex : protège l'UART (logs non mélangés)

typedef struct {
    uint8_t zone;                    // 0 = zone 1, 1 = zone 2
} CmdVanne_t;

QueueHandle_t     qVannes;           // queue : capteurs -> vannes
SemaphoreHandle_t semUrgence;        // sémaphore binaire : TaskBouton -> TaskUrgence

static int              seuil   = SEUIL_DEFAUT;
static volatile uint8_t urgence = 0; // 1 = état d'urgence actif


void MX_GPIO_Init(void);
void MX_USART2_Init(void);
void MX_ADC1_Init(void);

/* JOURNAL SÉRIE  */
void logMsg(const char *msg) {
    char buf[96];
    int n = snprintf(buf, sizeof(buf), "[%lu ms] %s\r\n",
                     (unsigned long)xTaskGetTickCount(), msg);
    xSemaphoreTake(mtxUart, portMAX_DELAY);
    HAL_UART_Transmit(&huart2, (uint8_t *)buf, n, 100);
    xSemaphoreGive(mtxUart);
}

/* LECTURE ADC (en %) */
int lirePourcent(uint32_t canal) {
    xSemaphoreTake(mtxAdc, portMAX_DELAY);
    ADC_ChannelConfTypeDef c = {0};
    const uint32_t tous[3] = {ADC_CHANNEL_0, ADC_CHANNEL_1, ADC_CHANNEL_4};

    c.SamplingTime = ADC_SAMPLINGTIME_COMMON_1;
    for (int i = 0; i < 3; i++) {            // désélectionne tous les canaux
        c.Channel = tous[i];
        c.Rank = ADC_RANK_NONE;
        HAL_ADC_ConfigChannel(&hadc1, &c);
    }
    c.Channel = canal;                       // sélectionne celui voulu
    c.Rank = ADC_RANK_CHANNEL_NUMBER;
    HAL_ADC_ConfigChannel(&hadc1, &c);

    HAL_ADC_Start(&hadc1);
    HAL_ADC_PollForConversion(&hadc1, 10);
    uint32_t val = HAL_ADC_GetValue(&hadc1);
    HAL_ADC_Stop(&hadc1);
    xSemaphoreGive(mtxAdc);
    return (int)(val * 100 / 4095);
}

/* TÂCHE BOUTON : surveille le bouton  */
/* Détecte un appui (front descendant) et DONNE le sémaphore binaire */
void TaskBouton(void *pv) {
    uint8_t precedent = 1;                   // pull-up : 1 = relâché
    for (;;) {
        uint8_t actuel = (HAL_GPIO_ReadPin(BTN_PORT, BTN_PIN) == GPIO_PIN_SET);
        if (precedent == 1 && actuel == 0) {
            xSemaphoreGive(semUrgence);      // événement critique signalé
        }
        precedent = actuel;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/* TÂCHE URGENCE (priorité max) */
void TaskUrgence(void *pv) {
    for (;;) {
        xSemaphoreTake(semUrgence, portMAX_DELAY);   // bloquée jusqu'à un appui

        urgence = !urgence;                          // chaque appui bascule l'état
        if (urgence) {
            for (int z = 0; z < NB_ZONES; z++)       // fermeture immédiate
                HAL_GPIO_WritePin(GPIOA, pinVanne[z], GPIO_PIN_RESET);
            HAL_GPIO_WritePin(LEDR_PORT, LEDR_PIN, GPIO_PIN_SET);
            xQueueReset(qVannes);                    // annule les ordres en attente
            logMsg("!!! ARRET D'URGENCE : vannes fermees !!!");
        } else {
            HAL_GPIO_WritePin(LEDR_PORT, LEDR_PIN, GPIO_PIN_RESET);
            logMsg("Urgence levee : reprise normale");
        }
    }
}

/*  TÂCHE SEUIL : lit le potentiomètre  */
void TaskSeuil(void *pv) {
    char buf[48];
    for (;;) {
        int nouveau = lirePourcent(ADC_CHANNEL_4);     // A2 = PA4
        int change = 0;

        xSemaphoreTake(mtxSeuil, portMAX_DELAY);       // section critique
        if (nouveau - seuil >= 2 || seuil - nouveau >= 2) {   // ignore le bruit
            seuil = nouveau;
            change = 1;
        }
        xSemaphoreGive(mtxSeuil);

        if (change) {
            snprintf(buf, sizeof(buf), "Seuil mis a jour : %d%%", nouveau);
            logMsg(buf);
        }
        vTaskDelay(pdMS_TO_TICKS(PERIODE_SEUIL));
    }
}

/* TÂCHE CAPTEURS (producteur de la queue) */
void TaskCapteurs(void *pv) {
    const uint32_t canaux[NB_ZONES] = {ADC_CHANNEL_0, ADC_CHANNEL_1};
    char buf[80];

    for (;;) {
        for (int z = 0; z < NB_ZONES; z++) {
            int h = lirePourcent(canaux[z]);

            xSemaphoreTake(mtxSeuil, portMAX_DELAY);   // lecture protégée
            int s = seuil;
            xSemaphoreGive(mtxSeuil);

            snprintf(buf, sizeof(buf), "Zone %d : humidite=%d%% (seuil=%d%%)",
                     z + 1, h, s);
            logMsg(buf);

            if (h < s && !urgence) {                   // sec ET pas d'urgence
                CmdVanne_t cmd = { (uint8_t)z };
                xQueueSend(qVannes, &cmd, 0);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(PERIODE_CAPTEURS));
    }
}

/* TÂCHE VANNES (consommateur de la queue)  */
void TaskVannes(void *pv) {
    CmdVanne_t cmd;
    TickType_t finOuverture[NB_ZONES] = {0, 0};
    uint8_t    ouverte[NB_ZONES]      = {0, 0};
    char buf[48];

    for (;;) {
        /* Attend un ordre 100 ms max pour surveiller les durées d'ouverture */
        if (xQueueReceive(qVannes, &cmd, pdMS_TO_TICKS(100)) == pdTRUE) {
            if (!urgence && !ouverte[cmd.zone]) {
                HAL_GPIO_WritePin(GPIOA, pinVanne[cmd.zone], GPIO_PIN_SET);
                ouverte[cmd.zone] = 1;
                finOuverture[cmd.zone] = xTaskGetTickCount() + pdMS_TO_TICKS(DUREE_VANNE_MS);
                snprintf(buf, sizeof(buf), "Vanne %d OUVERTE (%d s)",
                         cmd.zone + 1, DUREE_VANNE_MS / 1000);
                logMsg(buf);
            }
        }

        /* Fermeture : durée écoulée OU urgence */
        for (int z = 0; z < NB_ZONES; z++) {
            if (ouverte[z] &&
                (urgence || (int32_t)(xTaskGetTickCount() - finOuverture[z]) >= 0)) {
                HAL_GPIO_WritePin(GPIOA, pinVanne[z], GPIO_PIN_RESET);
                ouverte[z] = 0;
                snprintf(buf, sizeof(buf), "Vanne %d FERMEE", z + 1);
                logMsg(buf);
            }
        }
    }
}

void loop() {}  



int main(void) {
    HAL_Init();
    MX_GPIO_Init();
    MX_USART2_Init();
    MX_ADC1_Init();

    qVannes    = xQueueCreate(8, sizeof(CmdVanne_t));
    semUrgence = xSemaphoreCreateBinary();

    mtxSeuil = xSemaphoreCreateMutex();
    mtxAdc   = xSemaphoreCreateMutex();
    mtxUart  = xSemaphoreCreateMutex();

    xTaskCreate(TaskUrgence,  "Urgence",  192, NULL, 4, NULL);   // priorité max
    xTaskCreate(TaskBouton,   "Bouton",   128, NULL, 3, NULL);
    xTaskCreate(TaskVannes,   "Vannes",   256, NULL, 2, NULL);
    xTaskCreate(TaskCapteurs, "Capteurs", 256, NULL, 1, NULL);
    xTaskCreate(TaskSeuil,    "Seuil",    192, NULL, 1, NULL);

    logMsg("Systeme d'arrosage demarre");
    vTaskStartScheduler();
    while (1) {}
}

/* INITIALISATIONS  */
void MX_GPIO_Init(void) {
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();

    GPIO_InitTypeDef g = {0};

    /* Vannes (sorties) */
    g.Mode  = GPIO_MODE_OUTPUT_PP;
    g.Pull  = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    g.Pin   = VANNE1_PIN | VANNE2_PIN;
    HAL_GPIO_Init(GPIOA, &g);

    /* LED rouge d'urgence */
    g.Pin = LEDR_PIN;
    HAL_GPIO_Init(LEDR_PORT, &g);

    /* Bouton : entrée avec pull-up  */
    g.Pin  = BTN_PIN;
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(BTN_PORT, &g);
}

void MX_USART2_Init(void) {
    __HAL_RCC_USART2_CLK_ENABLE();
    GPIO_InitTypeDef g = {0};
    g.Pin = GPIO_PIN_2 | GPIO_PIN_3;
    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    g.Alternate = GPIO_AF1_USART2;
    HAL_GPIO_Init(GPIOA, &g);

    huart2.Instance = USART2;
    huart2.Init.BaudRate = 115200;
    huart2.Init.WordLength = UART_WORDLENGTH_8B;
    huart2.Init.StopBits = UART_STOPBITS_1;
    huart2.Init.Parity = UART_PARITY_NONE;
    huart2.Init.Mode = UART_MODE_TX_RX;
    huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    huart2.Init.OverSampling = UART_OVERSAMPLING_16;
    HAL_UART_Init(&huart2);
}

void MX_ADC1_Init(void) {
    __HAL_RCC_ADC_CLK_ENABLE();
    GPIO_InitTypeDef g = {0};
    g.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_4;   // A0, A1, A2
    g.Mode = GPIO_MODE_ANALOG;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &g);

    hadc1.Instance = ADC1;
    hadc1.Init.ClockPrescaler = ADC_CLOCK_SYNC_PCLK_DIV2;
    hadc1.Init.Resolution = ADC_RESOLUTION_12B;
    hadc1.Init.DataAlign = ADC_DATAALIGN_RIGHT;
    hadc1.Init.ScanConvMode = ADC_SCAN_SEQ_FIXED;
    hadc1.Init.EOCSelection = ADC_EOC_SINGLE_CONV;
    hadc1.Init.LowPowerAutoWait = DISABLE;
    hadc1.Init.LowPowerAutoPowerOff = DISABLE;
    hadc1.Init.ContinuousConvMode = DISABLE;
    hadc1.Init.NbrOfConversion = 1;
    hadc1.Init.DiscontinuousConvMode = DISABLE;
    hadc1.Init.ExternalTrigConv = ADC_SOFTWARE_START;
    hadc1.Init.ExternalTrigConvEdge = ADC_EXTERNALTRIGCONVEDGE_NONE;
    hadc1.Init.DMAContinuousRequests = DISABLE;
    hadc1.Init.Overrun = ADC_OVR_DATA_PRESERVED;
    hadc1.Init.SamplingTimeCommon1 = ADC_SAMPLETIME_12CYCLES_5;
    hadc1.Init.SamplingTimeCommon2 = ADC_SAMPLETIME_12CYCLES_5;
    hadc1.Init.OversamplingMode = DISABLE;
    hadc1.Init.TriggerFrequencyMode = ADC_TRIGGER_FREQ_HIGH;
    HAL_ADC_Init(&hadc1);
    HAL_ADCEx_Calibration_Start(&hadc1);
}