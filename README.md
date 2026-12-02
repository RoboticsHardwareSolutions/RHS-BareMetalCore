# RHS BareMetalCore

Bare-metal framework for STM32 microcontrollers (Cortex-M0+ / M3 / M7, C11): thin FreeRTOS
wrappers, a peripheral HAL, board support and ready-made services — an RTT command line,
CANopen, Mongoose networking with Modbus TCP, and a USB bridge to every device of the board.

It is the `thirdparty/rhs` submodule of
[BMPLC_Quick_Project](https://github.com/RoboticsHardwareSolutions/BMPLC_Quick_Project).
**For the BareMetal PLC controllers use that project** — it brings the board files, toolchains
and test infrastructure. This README is for integrating RHS into a board project of your own.

User documentation for the PLCs lives in the
[BareMetal PLCs Vault](https://roboticshardwaresolutions.github.io/BareMetal-PLCs-Vault/).

- [Requirements](#requirements)
- [Integrating into a project](#integrating-into-a-project)
- [CMake options](#cmake-options)
- [Module index](#module-index)
- [Conventions](#conventions)
- [Version information](#version-information)
- [Crash hooks](#crash-hooks)
- [Formatting](#formatting)

## Requirements

- CMake ≥ 3.24, `arm-none-eabi-gcc`
- Git submodules next to `rhs/` in your `thirdparty/` directory:

| Submodule | Provides |
|---|---|
| [CMSIS_6](https://github.com/ARM-software/CMSIS_6) | CMSIS core headers |
| `cmsis-device-<f1\|f4\|f7\|g0>` (e.g. [cmsis-device-f7](https://github.com/STMicroelectronics/cmsis-device-f7)) | device header, startup file |
| `stm32<f>xx-hal-driver` (e.g. [stm32f7xx-hal-driver](https://github.com/STMicroelectronics/stm32f7xx-hal-driver)) | STM32 HAL sources |
| [FreeRTOS-Kernel](https://github.com/FreeRTOS/FreeRTOS-Kernel) | the `freertos_kernel` target |
| [RTT](https://github.com/SEGGERMicro/RTT) | SEGGER RTT, the `RTT` target |
| [mlib](https://github.com/P-p-H-d/mlib) | M\*LIB containers, the `mlib` target |

- Provided by your project: `FreeRTOSConfig.h`, the family's `stm32*fxx_hal_conf.h`, the startup
  file, a linker script, and a `main.c` that calls `rhs_init()` / `rhs_hal_init()`, starts the
  threads listed in `RHS_SERVICES[]` and boots the scheduler.

## Integrating into a project

### 1. Submodule

```sh
git submodule add https://github.com/RoboticsHardwareSolutions/RHS-BareMetalCore.git thirdparty/rhs
```

### 2. `thirdparty/CMakeLists.txt`

`rhs/CMakeLists.txt` stops with a `FATAL_ERROR` unless the `freertos_kernel`, `RTT` and `mlib`
targets exist and the cache variable `FREERTOS_HEAP` is a bare `1`-`5` digit (it is compiled into
`core/memmgr.c`, whose `realloc()` reads the FreeRTOS heap header). FreeRTOS needs its port
selected per core:

```cmake
####################### FreeRTOS ############################
add_library(freertos_config INTERFACE)
target_include_directories(freertos_config SYSTEM INTERFACE ../core/inc)   # where FreeRTOSConfig.h is
target_compile_definitions(freertos_config INTERFACE projCOVERAGE_TEST=0)

set(FREERTOS_HEAP "4" CACHE STRING "" FORCE)
# cortex-m0plus -> GCC_ARM_CM0, cortex-m3 -> GCC_ARM_CM3, cortex-m7 -> GCC_ARM_CM7,
# cortex-m4 -> GCC_ARM_CM4F (hard float) or GCC_ARM_CM4_MPU
set(FREERTOS_PORT "GCC_ARM_CM7" CACHE STRING "" FORCE)

add_subdirectory(freertos)

####################### RTT ############################
add_library(RTT STATIC
        RTT/RTT/SEGGER_RTT_ASM_ARMv7M.S
        RTT/RTT/SEGGER_RTT_printf.c
        RTT/RTT/SEGGER_RTT.c
)
target_compile_definitions(RTT PUBLIC -DBUFFER_SIZE_DOWN=64 -DBUFFER_SIZE_UP=1024)
target_include_directories(RTT PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/RTT/RTT
        ${CMAKE_CURRENT_SOURCE_DIR}/RTT/Config)

####################### M*LIB ############################
add_library(mlib INTERFACE)
target_include_directories(mlib INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/mlib)

####################### RHS ############################
add_subdirectory(rhs)
```

### 3. Top-level `CMakeLists.txt`

```cmake
# After the toolchain file (compiler, -mcpu, HAL include paths, linker script) and project():
include(thirdparty/rhs/cmake/rhs.cmake)   # service()/start_up()/test(), version header

add_executable(${PROJECT_NAME} main.c ${BOARD_SOURCES} ${LINKER_SCRIPT})
target_link_libraries(${PROJECT_NAME} PUBLIC rhs rhs_hal)
target_link_options(${PROJECT_NAME} PUBLIC -T ${LINKER_SCRIPT} -Wl,-gc-sections,--print-memory-usage)

add_subdirectory(thirdparty)   # defines rhs and rhs_hal
add_subdirectory(apps)         # AFTER thirdparty: service()/test() link ${PROJECT_NAME} into rhs

rhs_report()                   # configure-time list of registered services / hooks / tests
```

Order matters: `include(.../rhs.cmake)` creates `${CMAKE_BINARY_DIR}/applications.c`, which the
`rhs` target compiles; every registration call appends to it, and it only links your library
into `rhs` once the `rhs` target exists. Registering from a directory added before `thirdparty/`
silently produces a firmware without that code.

### 4. Register your code

Registration is CMake-driven — no central list to maintain. Each of your directories is a
library named after its `project()`; put the matching call at the end of its `CMakeLists.txt`:

| Call | Signature | Registers |
|---|---|---|
| `service(handler "name" stack)` | `int32_t handler(void* context)` | a FreeRTOS task that never returns; started by the project's init code from `RHS_SERVICES[]` (`applications.h`) |
| `start_up(fn)` | `void fn(void)` | a hook run once by the `loader` service after all services are up (`RHS_START_UP[]`) — the place to register CLI commands |
| `test(fn [SELFTEST])` | `void fn(void)` | a function the `loader` runs once at boot (`RHS_TESTS[]`); compiled in **Debug builds only** unless `SELFTEST` is given. BMPLC_Quick_Project's convention: `fn` registers the test's CLI command, so the assertions run on demand |
| `service_option(RHS_SERVICE_<NAME> <dir>)` | — | rhs's own optional services: prints the ON/OFF line, exports the option as a compile definition of `rhs`, adds `<dir>` |

Link the rhs pieces you use from your library:

```cmake
cmake_minimum_required(VERSION 3.24)
project(my_app C)
set(CMAKE_C_STANDARD 11)

add_library(${PROJECT_NAME} STATIC my_app.c)
target_include_directories(${PROJECT_NAME} PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
target_link_libraries(${PROJECT_NAME} PRIVATE rhs rhs_hal)   # plus service targets: cli, usb_bridge, ...

service(my_app_srv "my_app" 2048)   # or start_up(my_app_start_up), test(my_app_test)
```

A task registered with `service()` is started for you; `start_up()` hooks are where applications
register their CLI commands (`cli_add_command(cli, "cmd", cb, ctx)` on `rhs_record_open(RECORD_CLI)`).
Worked examples: `BMPLC_Quick_Project/user_apps/` and `user_tests/`.

## CMake options

All flags are plain CMake variables set before `add_subdirectory(rhs)` (in quick: the
`toolchains/*.cmake` files). HAL modules are also pulled in transitively by the flags that need
them (`hal/CMakeLists.txt`), e.g. `RHS_DRIVER_EEPROM` → `rhs_hal_i2c`, `RHS_SERVICE_USB_BRIDGE`
→ `rhs_hal_can` + `rhs_hal_usb` + `rhs_hal_random`, `RHS_SERVICE_ETH_NET` → `rhs_hal_eth`.
`RHS_HAL_RTC` additionally defines `TIMESTAMPER_RTC` for the crash log. The renamed options
(`RHS_APPLICATION_*`, `RHS_CDC_NET_*`, `RHS_SERVICE_USB_*_BRIDGE`) are still accepted with a
deprecation warning. `PLC_TYPE` is optional and only labels the configure log.

| Group | Options |
|---|---|
| HAL | `RHS_HAL_ADC`, `RHS_HAL_CAN`, `RHS_HAL_ETH`, `RHS_HAL_FLASH_EX`, `RHS_HAL_I2C`, `RHS_HAL_RANDOM`, `RHS_HAL_RTC`, `RHS_HAL_SERIAL`, `RHS_HAL_SPEAKER`, `RHS_HAL_USB` (gpio, interrupt, cortex, power, version are always on) |
| BSP | `RHS_DRIVER_EEPROM` (I2C EEPROM on `rhs_hal_i2c`), `RHS_BSP_IO` (the PLCs' `IN0-4` / `OUT0-4` / `KEY0-4`) |
| Services | `RHS_SERVICE_NOTIFICATION`, `RHS_SERVICE_CAN_OPEN`, `RHS_SERVICE_USB_BRIDGE`, `RHS_SERVICE_ETH_NET`, `RHS_SERVICE_USB_CDC_NET` |
| Network addresses | `RHS_ETH_NET_IP` / `_GATEWAY` / `_NETMASK`, `RHS_USB_CDC_NET_IP` / `_GATEWAY` / `_NETMASK` (compile-time defaults of the transports) |

## Module index

Headers are the API reference — every module keeps its documentation next to its declarations.

### Core (`core/`)

| Module | Header | What it is |
|---|---|---|
| `thread` | [`thread.h`](core/thread.h) | FreeRTOS task wrapper: `rhs_thread_alloc` / `_alloc_service`, start, join, per-thread flags, `rhs_thread_scrub()` reaping finished threads |
| `thread_list` | [`thread_list.h`](core/thread_list.h) | snapshot of all threads (what the `top` CLI command prints) |
| `message_queue` | [`message_queue.h`](core/message_queue.h) | fixed-size message queue: `rhs_message_queue_put/get`, capacity/count queries, reset |
| `event_flag` | [`event_flag.h`](core/event_flag.h) | event flags (FreeRTOS event groups) with set / clear / wait |
| `mutex` | [`mutex.h`](core/mutex.h) | normal and recursive mutexes (`RHSMutexTypeNormal` / `Recursive`) |
| `semaphore` | [`semaphore.h`](core/semaphore.h) | counting and binary semaphores |
| `timer` | [`timer.h`](core/timer.h) | FreeRTOS software timers, one-shot / periodic, and `rhs_timer_pending_callback()` to defer work out of an ISR |
| `stream_buf` | [`stream_buf.h`](core/stream_buf.h) | stream buffer with trigger level |
| `record` | [`record.h`](core/record.h) | named object registry: `rhs_record_create` / `open` / `close` / `destroy`; `open()` blocks until the record exists |
| `api_lock` | [`api_lock.h`](core/api_lock.h) | `RHSApiLock` — an event flag used to make cross-thread API calls synchronous |
| `kernel` | [`kernel.h`](core/kernel.h) | scheduler state queries, `rhs_kernel_lock/unlock`, ticks, `rhs_delay_ms` / `_us` / `_tick` |
| `critical` | [`common.h`](core/common.h) | `RHS_CRITICAL_ENTER()` / `RHS_CRITICAL_EXIT()` |
| `log` | [`log.h`](core/log.h) | `RHS_LOG_E/W/I/D/T(tag, fmt, ...)` over RTT, level control, per-tag exclusion |
| `check` | [`check.h`](core/check.h) | `rhs_assert()`, `rhs_crash()`, the fault frame hook and the weak crash hooks (below) |
| `memmgr` | [`memmgr.h`](core/memmgr.h) | heap statistics (`memmgr_get_free_heap` …) on top of the FreeRTOS heap |
| `base`, `defines` | [`base.h`](core/base.h), [`defines.h`](core/defines.h) | `RHSStatus` codes, `MIN`/`MAX`/`UNUSED` and friends |
| `m_cstr_dup` | [`m_cstr_dup.h`](core/m_cstr_dup.h) | M\*LIB setup that routes its allocation failures to `rhs_crash()` |

### HAL (`hal/`)

One directory per peripheral, same layout as the services. Target names are `rhs_hal_<name>`.

| Module | Option | Header | What it is |
|---|---|---|---|
| `rhs_hal_gpio` | always on | [`rhs_hal_gpio.h`](hal/rhs_hal_gpio/rhs_hal_gpio.h) | pin / mode / pull / alternate-function abstraction, EXTI callbacks |
| `rhs_hal_interrupt` | always on | [`rhs_hal_interrupt.h`](hal/rhs_hal_interrupt/rhs_hal_interrupt.h) | ISR registration table (`rhs_hal_interrupt_set_isr`), IRQ names |
| `rhs_hal_cortex` | always on | [`rhs_hal_cortex.h`](hal/rhs_hal_cortex/rhs_hal_cortex.h) | early init, microsecond delays, cortex timers |
| `rhs_hal_power` | always on | [`rhs_hal_power.h`](hal/rhs_hal_power/rhs_hal_power.h) | reset and power control |
| `rhs_hal_version` | always on | [`rhs_hal_version.h`](hal/rhs_hal_version/rhs_hal_version.h) | device UID |
| `rhs_hal_adc` | `RHS_HAL_ADC` | [`rhs_hal_adc.h`](hal/rhs_hal_adc/rhs_hal_adc.h) | ADC: acquire/release, configure, read, VREFINT / temperature / VBAT conversion |
| `rhs_hal_can` | `RHS_HAL_CAN` | [`rhs_hal_can.h`](hal/rhs_hal_can/rhs_hal_can.h) | bxCAN and FDCAN: init with baud, tx/rx, async callbacks, statistics; bit-timing search in `rhs_hal_can_timing.c` |
| `rhs_hal_eth` | `RHS_HAL_ETH` | [`rhs_hal_eth.h`](hal/rhs_hal_eth/rhs_hal_eth.h) | RMII Ethernet MAC init / deinit for the Mongoose driver |
| `rhs_hal_flash_ex` | `RHS_HAL_FLASH_EX` | [`rhs_hal_flash_ex.h`](hal/rhs_hal_flash_ex/rhs_hal_flash_ex.h), [usage example](hal/rhs_hal_flash_ex/usage_example.md) | QSPI flash (MT25QL128ABA): read / write / block and chip erase |
| `rhs_hal_i2c` | `RHS_HAL_I2C` | [`rhs_hal_i2c.h`](hal/rhs_hal_i2c/rhs_hal_i2c.h) | I2C bus handles, acquire/release, `rhs_hal_i2c_rx`, device-ready probe |
| `rhs_hal_random` | `RHS_HAL_RANDOM` | [`rhs_hal_random.h`](hal/rhs_hal_random/rhs_hal_random.h) | hardware RNG, buffer fill, `rand()` wrap |
| `rhs_hal_rtc` | `RHS_HAL_RTC` | [`rhs_hal_rtc.h`](hal/rhs_hal_rtc/rhs_hal_rtc.h) | RTC date/time and Unix timestamps |
| `rhs_hal_serial` | `RHS_HAL_SERIAL` | [`rhs_hal_serial.h`](hal/rhs_hal_serial/rhs_hal_serial.h) | UART: framing, blocking tx, IRQ and DMA rx, DMA tx, RS485 direction control |
| `rhs_hal_speaker` | `RHS_HAL_SPEAKER` | [`rhs_hal_speaker.h`](hal/rhs_hal_speaker/rhs_hal_speaker.h) | PWM buzzer with acquire/release |
| `rhs_hal_usb` | `RHS_HAL_USB` | [`rhs_hal_usb.h`](hal/rhs_hal_usb/rhs_hal_usb.h), [`rhs_hal_cdc_net.h`](hal/rhs_hal_usb/rhs_hal_cdc_net.h) | TinyUSB device stack: CDC, mount callbacks, interface switching, TinyUSB networking callbacks |

### BSP (`bsp/`)

| Module | Option | Header | What it is |
|---|---|---|---|
| `eeprom` | `RHS_DRIVER_EEPROM` | [`eeprom.h`](bsp/eeprom/eeprom.h) | I2C EEPROM driver: `eeprom_init/read/write` |
| `io` | `RHS_BSP_IO` | [`io.h`](bsp/io/io.h) | the PLCs' digital I/O: `IN0_IS_HIGH()` … `OUT0_ON()`, `KEY0_ON()`, EXTI on inputs |

### Services (`applications/services/`)

Layout and naming rules: [applications/services/README.md](applications/services/README.md).
Each service has its own README with API and CLI commands.

| Service | Option | Kind | README |
|---|---|---|---|
| `cli` | always on | task `cli_srv` | [cli/README.md](applications/services/cli/README.md) |
| `loader` | always on | task `loader_srv` — runs `RHS_TESTS[]`, then `RHS_START_UP[]` | [loader/README.md](applications/services/loader/README.md) |
| `notification` | `RHS_SERVICE_NOTIFICATION` | task `notification_srv`, sound sequences | [notification/README.md](applications/services/notification/README.md) |
| `can_open` | `RHS_SERVICE_CAN_OPEN` | task `can_open_srv`, CANopen master on `co_stack`, CLI `can_open` | [can_open/README.md](applications/services/can_open/README.md) |
| `net` | with either transport | library + worker threads, HTTP / TCP listeners | [net/README.md](applications/services/net/README.md) |
| `net/eth_net` | `RHS_SERVICE_ETH_NET` | physical Ethernet (RMII) transport | [net/eth_net/README.md](applications/services/net/eth_net/README.md) |
| `net/usb_cdc_net` | `RHS_SERVICE_USB_CDC_NET` | USB device network (RNDIS / ECM / NCM) transport | [net/usb_cdc_net/README.md](applications/services/net/usb_cdc_net/README.md) |
| `net/modbus_tcp` | with `net` | Modbus TCP server on a `Net` instance | [net/README.md](applications/services/net/README.md) |
| `usb_bridge` | `RHS_SERVICE_USB_BRIDGE` | start-up hook `usb_bridge_start_up`; USB ↔ CAN (SLCAN) / RS232 / RS485 / RS422 / Ethernet, Bridge / App / Both modes, CLI `usb` | [usb_bridge/README.md](applications/services/usb_bridge/README.md) |

## Conventions

- **Fail fast.** `rhs_assert()` / `rhs_crash()` log file, line and message over RTT, dump the
  exception frame when called from a fault handler, halt under a debugger and reset otherwise.
  Core code has no error-recovery paths — do not add silent fallbacks.
- **Logging.** `RHS_LOG_x(TAG, fmt, ...)`; every `.c` file defines its own `#define TAG`.
- **Records.** Services publish themselves as records (`RECORD_CLI`, `RECORD_CAN_OPEN`, …);
  the pointer from `rhs_record_open()` is valid only until `rhs_record_close()`, both from the
  same thread.
- **Services.** `<name>.h` public API, `<name>_i.h` internals, entry points `<name>_srv` /
  `<name>_start_up`, prefix `<name>_` / `<Name>`, `#pragma once` headers — see
  [applications/services/README.md](applications/services/README.md).
- **Style.** Allman braces, 4-space indent, 120 columns (`.clang-format` of rlibhelper).

## Version information

`cmake/git_sha.cmake` (included by `rhs.cmake`) writes `${CMAKE_BINARY_DIR}/generation/rhs_version.h`
at configure time: `PROJECT_VERSION_MAJOR/MINOR/PATCH` and `PROJECT_GIT_SHA1` from
`git describe --tags` of the top-level project, the same for every submodule listed in its
`.gitmodules` (and FetchContent / `RHS_EXTERNAL_DEPS` entries), plus `PRINT_ALL_VERSIONS()`.
The `info` CLI command prints it — with a J-Link connected, the firmware reports every
component's version without touching the build directory.

## Crash hooks

Two weak functions are called from the crash path (`core/check.c`); implement them in the
project to persist crashes or to drive outputs to a safe state. With `rhs_hal_rtc` built the
message is prefixed with the wall-clock time, otherwise with the tick count.

```c
#include <stdarg.h>
#include <stdio.h>

void rhs_log_save(char* str, ...)
{
    va_list args;
    va_start(args, str);
    char line[128];
    vsnprintf(line, sizeof(line), str, args);   // e.g. write to an external EEPROM / send over UART
    va_end(args);
}

void rhs_crash_action(void)
{
    // called first, before anything is logged: e.g. switch all outputs off
}
```

`rhs_log_save()` is also what `rhs_assert()` calls. A naked fault handler that captured the
stacked registers hands them over with `rhs_set_fault_frame()` so the crash log shows the real
`r0`-`psr`. If neither hook is implemented the weak defaults do nothing.

## Formatting

`CMakeLists.txt` registers a `rhs_format` target (`clang-format -i`, rlibhelper's style) over
every `.c`/`.h` of the repository. It needs `clang-format` on the `PATH` and the
[rlibhelper](https://github.com/RoboticsHardwareSolutions/rlibhelper) repository — vendored as a
`thirdparty/rlibhelper` submodule (as in BMPLC_Quick_Project) or fetched with `FetchContent`.
