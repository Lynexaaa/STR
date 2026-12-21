# Smart Irrigation System — STM32 & FreeRTOS

<p align="center">
  <a href="https://wokwi.com/projects/484058356474139649"><img alt="Open Wokwi simulation" src="https://img.shields.io/badge/Wokwi-Open%20simulation-087F73?style=flat-square"></a>
  <img alt="Language C" src="https://img.shields.io/badge/Language-C-28435B?style=flat-square">
  <img alt="Board STM32 NUCLEO-C031C6" src="https://img.shields.io/badge/Board-NUCLEO--C031C6-28435B?style=flat-square">
  <img alt="RTOS FreeRTOS" src="https://img.shields.io/badge/RTOS-FreeRTOS-087F73?style=flat-square">
</p>

An embedded real-time irrigation controller for two independent zones, implemented in **C** with **STM32 HAL** and **FreeRTOS**. The prototype combines periodic analog measurements, configurable moisture thresholds, timed valve control and a prioritized emergency-stop mechanism.

> **[Explore the interactive Wokwi simulation →](https://wokwi.com/projects/484058356474139649)**

## Overview

The project demonstrates how an RTOS can coordinate sensor acquisition and actuator control without placing every operation in a single blocking loop. Each responsibility is assigned to a dedicated task, with explicit priorities and synchronization mechanisms for inter-task communication.

| Dual-zone control | Configurable threshold | Emergency mode |
| --- | --- | --- |
| Two simulated moisture inputs and independent valve outputs | A dedicated analog input adjusts the moisture target at runtime | A push-button signals the highest-priority task to close both outputs and clear pending commands |

The project is a **simulation prototype**. Potentiometers emulate moisture sensors and LEDs represent the valves.

## 1. Software architecture

```mermaid
flowchart TD
    subgraph Inputs
        M["Moisture inputs • PA0 / PA1"]
        T["Threshold input • PA4"]
        B["Emergency button • PA7"]
    end
    subgraph RTOS["STM32 / FreeRTOS"]
        S["TaskCapteurs • P1"]
        TH["TaskSeuil • P1"]
        V["TaskVannes • P2"]
        BT["TaskBouton • P3"]
        E["TaskUrgence • P4"]
        Q[["qVannes • Queue"]]
        SEM[["semUrgence • Semaphore"]]
        SH["Shared threshold"]
    end
    M --> S
    T --> TH --> SH --> S
    S --> Q --> V
    B --> BT --> SEM --> E
    V --> O["Valve LEDs • PA5 / PA6"]
    E --> R["Emergency LED • PC7"]
    E -. "Force outputs low" .-> O
    E -. "Clear pending commands" .-> Q
    classDef normal fill:#16645D,color:#FFFFFF,stroke:#0D9488
    classDef emergency fill:#A2394C,color:#FFFFFF,stroke:#FB7185
    classDef ipc fill:#28435B,color:#FFFFFF,stroke:#7DD3FC
    class S,TH,V normal
    class BT,E,R emergency
    class Q,SEM,SH ipc
```

### Task scheduling

Higher numerical values represent higher configured FreeRTOS task priorities. Timing values below are nominal delays configured in the source code, not measured execution guarantees.

| Task | Priority | Trigger / interval | Responsibility |
| --- | :---: | --- | --- |
| `TaskUrgence` | 4 | Binary semaphore | Toggle emergency state, force both valve outputs low, clear pending commands |
| `TaskBouton` | 3 | 20 ms poll | Detect a falling edge on the active-low emergency input |
| `TaskVannes` | 2 | Queue receive, 100 ms timeout | Open valves on valid commands and monitor closing deadlines |
| `TaskCapteurs` | 1 | 5 s delay | Read both moisture inputs and enqueue commands when needed |
| `TaskSeuil` | 1 | 1 s delay | Read and update the shared threshold |

### Inter-task communication

| FreeRTOS primitive | Object | Purpose |
| --- | --- | --- |
| Queue | `qVannes` | Eight-entry command buffer between sensor and valve tasks |
| Binary semaphore | `semUrgence` | Notify the emergency task of a button event |
| Mutex | `mtxAdc` | Serialize access to the shared ADC |
| Mutex | `mtxSeuil` | Protect the shared moisture threshold |
| Mutex | `mtxUart` | Prevent interleaved serial log messages |

## 2. Hardware interface

| Component in Wokwi | STM32 pin | Peripheral / function |
| --- | --- | --- |
| Potentiometer 3 (`pot3`) | PA0 | ADC1 channel 0 — zone 1 moisture |
| Potentiometer 2 (`pot2`) | PA1 | ADC1 channel 1 — zone 2 moisture |
| Potentiometer 1 (`pot1`) | PA4 | ADC1 channel 4 — threshold |
| Push button (`btn1`) | PA7 | GPIO input with internal pull-up |
| Green LED (`led4`) | PA5 | GPIO output — valve 1 |
| Blue LED (`led3`) | PA6 | GPIO output — valve 2 |
| Red LED (`led1`) | PC7 | GPIO output — emergency indicator |
| Serial monitor | PA2 / PA3 | USART2 TX / RX — 115200 baud, 8N1 |

## 3. Control logic

1. Convert each 12-bit ADC reading to a simulated percentage from 0 to 100.
2. Compare each zone reading with the shared threshold.
3. When the reading is below the threshold and emergency mode is inactive, enqueue an irrigation command.
4. The valve task opens the corresponding output if it is not already open, then tracks its closing deadline.
5. A button press signals the emergency task, which toggles emergency mode. On activation, the task drives both valve outputs low and resets the command queue.
6. A subsequent button press clears the emergency state so normal control can resume.

### Parameters

Configuration constants are defined near the top of [main.c](main.c).

| Parameter | Initial / configured value |
| --- | ---: |
| Number of zones | 2 |
| Initial moisture threshold | 50% |
| Moisture reading delay | 5,000 ms |
| Threshold reading delay | 1,000 ms |
| Valve opening duration | 10,000 ms |
| Threshold update filter | Change of at least 2 percentage points |
| UART baud rate | 115,200 |

## 4. Run the simulation

No physical hardware is required to explore the supplied Wokwi project.

1. Open the [original Wokwi project](https://wokwi.com/projects/484058356474139649) and start the simulation.
2. Open its serial monitor.
3. Set the threshold with `pot1` and adjust `pot3` or `pot2` to simulate a dry zone.
4. Observe the corresponding green or blue valve indicator and the serial diagnostics.
5. Press the emergency button and observe the red indicator and valve outputs; press again to request recovery.

### Suggested validation scenarios

These are proposed checks, not reported test results.

| Scenario | Expected behavior |
| --- | --- |
| Both moisture readings are above the threshold | No new irrigation command |
| Only zone 1 is below threshold | Green valve indicator activates |
| Only zone 2 is below threshold | Blue valve indicator activates |
| Both readings are below threshold | Both zones can activate independently |
| A valve reaches its closing deadline | Its indicator switches off |
| Emergency button is pressed during irrigation | Both valve outputs are driven low and the red LED turns on |
| Emergency mode is active | New commands should be inhibited |
| Emergency mode is cleared | Red LED turns off; normal processing should resume |

The source archive contains the Wokwi firmware and circuit files; it does not contain a complete standalone STM32CubeIDE or command-line build configuration.

## 5. Repository structure

```text
.
├── main.c                     # Firmware and FreeRTOS tasks
├── diagram.json               # Wokwi hardware circuit
├── libraries.txt              # STM32duino FreeRTOS dependency
├── wokwi-project.txt          # Original Wokwi project reference
└── README.md
```

## 6. Engineering scope & next steps

The firmware illustrates embedded C, peripheral initialization, analog acquisition, task prioritization, queue-based event handling, mutual exclusion and serial diagnostics.

The emergency mechanism is a software prototype, not a certified safety function. Before deployment with real pumps or valves, the implementation would need hardware-appropriate drivers and independent safety measures, explicit synchronization of emergency state and GPIO updates, error handling for HAL/RTOS calls, button debouncing, sensor calibration and measured timing validation.

**Verification status:** Documentation is based on the supplied firmware and circuit configuration; the validation scenarios are proposed, not executed test results.

---

**Technology stack:** Embedded C · STM32C0 · STM32 HAL · FreeRTOS · Wokwi
