# CHANGELOG

## [0.2.3] - 2026-12-02
### Added
- `RHSGpioAltFnOTG_FS` / `RHSGpioAltFnETH` in `rhs_hal_gpio`: AF10 (OTG_FS D-/D+ on PA11/PA12) and AF11 (Ethernet RMII) on STM32F4/F7

### Changed
- `rhs_hal_usb` configures D-/D+ through `rhs_hal_gpio` on every board instead of the old `old_rhs_hal_gpio.h` macros: BMPLC_M's push-pull-low / floating-input sequence and BMPLC_XL's OTG_FS alternate function + strap PG10 check now go through the same `usb_pins_*` helpers G0B1 already used. `usb_pins_drive_low()` writes ODR low *before* switching the pins to outputs, so the driver starts low instead of from the level the previous mode left in ODR (the new HAL pre-drives it high for alternate-function pins); the strap is read with its pull-down in `rhs_hal_usb_disable()` too now (was a floating input there, unlike init/reinit and `rhs_hal_can`)
- `rhs_hal_eth` does the same: the nine RMII pins are one `RHSGpioPin` table configured through `rhs_hal_gpio_init_ex()` with `RHSGpioAltFnETH` (init) and `rhs_hal_gpio_init()` input/no-pull (deinit) -- the last `old_rhs_hal_gpio.h` user, the header is gone

## [0.2.2] - 2026-12-01
### Added
- `usb_bridge`'s Eth target now works in App mode on boards without a physical Ethernet MAC (`RHS_SERVICE_USB_CDC_NET` alone is enough -- e.g. BMPLC_M): the USB/NCM half and the device/MAC half are gated separately in `usb_bridge_eth.c`, and a mode-aware `eth_unsupported()` rejects Bridge/BridgeApp with a clear reason instead of compiling the whole target out
- `usb_bridge_eth_link_up()` (`usb_bridge.h`) plus a `link:` line in `usb state` / `usb_bridge_echo state`: the real PHY link state for callers that need to wait for the device side to be usable -- autonegotiation against a real switch takes seconds and varies per port, so a fixed settle delay is the wrong tool (found the hard way on the HIL bench)
- `usb_bridge_set_open_callback()` / `UsbBridgeOpenCallback` (`usb_bridge.h`): fires from the bridge thread on every `UsbBridgeState.open` edge (serial DTR, SLCAN open/close, Eth USB-network up), so applications stop polling `usb_bridge_get_state()`; new internal `UsbBridgeEvtOpenChanged` wakes the worker when the edge happens on TinyUSB's own task context

### Fixed
- `rhs_hal_eth_init()` never enabled SYSCFG's APB2 clock before writing `SYSCFG_PMC_MII_RMII_SEL`, so on a cold boot the RMII selection was silently dropped and the MAC stayed in MII mode -- `ETH->DMABMR`'s software reset then never self-cleared and `eth_start()` hung forever (confirmed on BMPLC_XL; every mongoose F4/F7 tutorial enables this clock first, this file never did)
- `usb_bridge`'s `eth_stop()` double-freed `eth_ifp.recv_queue.buf`/`tx.buf` by calling `mg_tcpip_free()` and then `mg_mgr_free()` (which already calls `mg_tcpip_free()` internally) -- FreeRTOS Assert in `heap_4.c` on `usb stop`; same bug class as the earlier `usb_bridge_echo` "eth ip" fix, confirmed independently on the real-MAC path
- `eth_stop()` (`usb_bridge_eth.c`) and `eth_net_stop()` (`eth_net.c`) freed mongoose's receive queue while `ETH_IRQn` was still enabled: the promiscuous MAC keeps delivering bench broadcast traffic into the just-freed heap, corrupting it -- a delayed HardFault in FreeRTOS queue internals when the next bridge target started (100% reproducible on eth -> rs232 switching). Both now disable the MAC/IRQ first, free second
- `eth_backend_stop()` (`usb_bridge_eth.c`) restores USB correctly when nothing was active before Eth: `rhs_hal_usb_reinit()` provides the disconnect pulse the host needs (interface now disappears in ~1.2 s instead of a 30-90 s "stopped responding" timeout), and deliberately does NOT call `tusb_init()` -- nothing would pump `tud_task()` for it, and the stale half-initialized instance broke the next target's own `tusb_init()` (host never saw a working CDC-ACM device)
- `eth_poll()` and `usb_send()` (`usb_bridge_eth.c`) now use `tud_task_ext(10, false)` instead of the indefinitely-blocking `tud_task()`: the bridge worker services the app queue only between polls, so a quiet USB link parked it until the host happened to send something -- application->device frames sat in the queue for seconds (confirmed on BMPLC_XL, Both mode), and `usb_send()`'s 100 ms deadline could be overshot arbitrarily for the same reason

## [0.2.1] - 2026-11-30
### Added
- `UsbBridgeTargetRs422`: `usb_bridge`'s serial backend now has RS232/RS485/RS422 as full bridge targets (not App-mode-only) -- RS422 only exists on BMPLC_M, rejected with a clear reason everywhere else (`usb_bridge_serial.c`'s `serial_unsupported()`, before `rhs_hal_serial_init()` would otherwise crash the board); CLI `usb rs422 [bridge|app|both] [baud]`
- DMA RX for RS232/RS422 in `usb_bridge_serial.c` wherever the board has it (`uart_has_dma()`), on top of RS485-on-BMPLC_XL's existing DMA from `[0.2.0]`'s `rhs_hal_serial` redesign

### Fixed
- BMPLC_M: `USB_LP_IRQn` NVIC priority lowered from 5 to 7 (`rhs_hal_usb.c`), tied with `rhs_hal_serial`'s byte-mode RX interrupt (raised from the default/Normal priority to Highest, `rhs_hal_serial.c`) -- a continuously re-pending priority-5 USB interrupt always won NVIC's tie-break arbitration over a lower-urgency UART RX interrupt, which could silently drop almost all device->USB bytes under a sustained bidirectional load; confirmed on hardware (`usb_bridge_test`'s `test_concurrent_bidirectional_large_volume[rs232]` dropped to <1% delivery before this fix) and fixed by both equalizing the priority and moving RS232/RS422 to DMA RX (so the one interrupt that still matters is a low-rate "some data is ready" notification, not a per-byte one)
- RS485 byte-mode RX (the one target that stays byte-mode everywhere by design, see `uart_has_dma()`'s doc comment): a byte delivered alongside `RHSHalSerialRxEventFrameError`/`NoiseError` is now dropped and counted (`device_errors`) instead of forwarded to the host -- releasing the DE pin after a transmission leaves an RS485 bus briefly undriven while the transceiver's own disable/enable propagation delay plays out, and most RS485 networks bias an undriven bus toward a level a UART samples as a spurious framed byte; confirmed on real hardware
- `usb_bridge_serial.c`'s USB-originated write path (`serial_on_events()`) now also drains device RX once per USB chunk, belt-and-suspenders on top of DMA RX's own silicon-side capture (matters most for RS485-on-BMPLC_M, the one channel without DMA) -- guarded behind `usb_bridge_has_device()`, since an earlier version of this same change crashed on a NULL `rx_stream`/`serial` dereference in pure App mode

### Documentation
- `usb_bridge/README.md`: RS422 target row, CLI usage string, new serial Bridge/Both/baud-matrix/stress test files listed

## [0.2.0] - 2026-11-30
### Added
- New `usb_bridge` service (`RHS_SERVICE_USB_BRIDGE`): one USB bridge with targets CAN (SLCAN over CDC), RS232, RS485 (raw bytes over CDC) and Eth (L2 frames over NCM, boards with `RHS_HAL_ETH`), and modes Bridge (USB <-> device), App (USB <-> application API) and Bridge+App; one bridge at a time; CLI `usb <target> [bridge|app|both] [baud]`, `usb stop`, `usb state`
- `rhs_hal_can` on STM32G0B1 (FDCAN1 PB8/PB9 through rcan), in `rhs_hal_can_fdcan.c`; interrupt `RHSHalInterruptIdFDCANIT0`
- `rhs_hal_cdc_acquire()` / `rhs_hal_cdc_release()`: reserve the USB CDC port
- `rhs_hal_usb_is_available()`: false on BMPLC_XL with strap PG10 low
- `rhs_hal_usb_add_mount_callback()` / `rhs_hal_usb_remove_mount_callback()` / `rhs_hal_usb_is_mounted()`: USB mount state (host configured the device, bus not suspended) from the TinyUSB `tud_mount_cb` / `tud_umount_cb` / `tud_suspend_cb` / `tud_resume_cb`; without VBUS sensing a pulled cable is reported as unmounted through suspend; up to 4 subscribers
- `usb_bridge_check()`: why a bridge cannot start; the CLI `usb` prints it, e.g. `error: eth bridge: not supported on this board: no Ethernet (RHS_HAL_ETH)` on G0B1 or `error: can bridge: ... CAN and USB share SRAM on STM32F103 ...` on BMPLC_M (CAN target there only in app mode)
- `rhs_hal_serial` public API redesigned, `furi_hal_serial`-inspired: `rhs_hal_serial_configure_framing()` (data bits/parity/stop bits -- `rhs_hal_serial_init()` keeps defaulting to 8N1 until this is called, instead of only ever supporting 8N1), `rhs_hal_serial_enable_direction()` / `disable_direction()` (explicit half-duplex direction control, no-op on channels without a DE pin), pull-style `rhs_hal_serial_dma_rx()` (consumer-paced ring-buffer reads instead of a push-only DMA RX callback)
- Real DMA TX/RX for RS232 (BMPLC_M + BMPLC_XL), RS422 (BMPLC_M), RS485 (BMPLC_XL) in `rhs_hal_serial`; RS485 on BMPLC_M stays IRQ-only by design (UART5 has no DMA request mapping on STM32F103, RM0008)
- `RHSHalInterruptIdDMA1Stream1` / `DMA2Channel3` / `DMA2Channel5` and their ISR dispatch in `rhs_hal_interrupt`
- `RHSGpioAltFnUSART3` / `USART6` in `rhs_hal_gpio`
- `user_tests/serial_hal_test`: HIL coverage for `rhs_hal_serial` (RS232/RS485/RS422) on BMPLC_M and BMPLC_XL -- byte-mode and DMA TX/RX round-trip, multiple baud rates and live baud switching mid-session, non-default framing, DMA ring-buffer wraparound and sustained multi-KB volume (verified via a running CRC32, not a raw hex dump -- an unanchored RTT read can latch onto a stale leftover response from an earlier poll), RX event counters (Idle/FrameError via a deliberate `send_break()`), byte-mode RX software-queue overflow, two DMA channels running concurrently, `deinit()` racing an in-flight DMA TX, zero-baud rejection, repeated init/deinit

### Changed
- **Breaking:** `usb_serial_bridge` and `net/usb_eth_bridge` replaced by `usb_bridge` (targets RS232/RS485 and Eth): `usb_serial_bridge_*` / `UsbSerialBridgeConfig` / `usb_eth_bridge_*` removed, CLI `usb_bridge -rs232|-rs485` and `usb_eth_bridge_app` replaced by `usb rs232|rs485|eth`; `RHS_SERVICE_USB_SERIAL_BRIDGE` / `RHS_SERVICE_USB_ETH_BRIDGE` map to `RHS_SERVICE_USB_BRIDGE` with a deprecation warning. Unimplemented `flow_pins` / `baudrate_mode` / `software_de_re` dropped
- **Breaking:** USB CDC has one port: `CFG_TUD_CDC 1`, dual CDC descriptor removed, `rhs_hal_cdc_*` functions lose the port number argument, `usb_single_cdc_desc` renamed to `usb_cdc_desc`; the CLI stays on RTT
- `rhs_hal_serial` is no longer enabled by a service, only by `RHS_HAL_SERIAL`
- Services follow one layout and naming scheme, see `applications/services/README.md`: `<name>.h` / `<name>_i.h` / `<name>.c`, entry points `<name>_srv` / `<name>_start_up`, `TAG "<name>"`, one CMakeLists template
- CMake options `RHS_APPLICATION_ETH_NET` / `USB_CDC_NET` / `USB_ETH_BRIDGE` renamed to `RHS_SERVICE_*`, `RHS_CDC_NET_*` renamed to `RHS_USB_CDC_NET_*` (old names still accepted with a deprecation warning)
- New `service_option()` CMake helper for optional services
- **Breaking:** `usb_serial_enable/disable/set_config/get_config/get_state` renamed to `usb_serial_bridge_start/stop/set_config/get_config/get_state`, `UsbSerialConfig/State` to `UsbSerialBridgeConfig/State`, `EthPhyConfig` to `EthNetPhyConfig`, `od_common_defs.h` to `can_open_od.h`, CMake targets `cdc_net` and `can_open_srv` to `usb_cdc_net` and `can_open`
- `net` no longer depends on the rhs checkout path (`CMAKE_SOURCE_DIR/thirdparty/rhs`)
- **Breaking:** `rhs_hal_serial_tx()` returns `bool` (`false` on a bounded TXE/TC timeout) instead of `void`
- `thirdparty/rserial` submodule removed entirely; `rhs_hal_serial` now drives UART/DMA registers directly through LL instead of going through it (nothing else in the module used HAL -- this was the only remaining `HAL_UART_Init`/`HAL_RS485Ex_Init` call site)

### Fixed
- USB CDC stop hung on STM32F7: the USB clock was disabled before the TinyUSB task ran `tusb_deinit()`, the dwc2 core reset then waited forever
- `can_open`: events arriving together (e.g. RX and TX) were dropped
- `rhs_hal_serial` hardened after a dedicated review + HIL pass: RX IDLE/overrun/noise/framing-error flag handling on STM32F103, an unbounded `rhs_hal_serial_tx()` busy-wait with no timeout, an out-of-bounds array read on a bad channel id, an unclosed DMA TX left running across `deinit()`, a GPIO glitch during the AF-mode transition on STM32F103 that put a false low-level byte on idle-high UART/CAN TX lines, a missing `USART6_IRQHandler` (RS485 byte-mode RX never worked on BMPLC_XL before this), and an unimplemented `RHSGpioSpeedVeryHigh` on F7/G0
- `rhs_hal_serial_dma_rx()` / `rhs_hal_serial_dma_rx_bytes_available()`: the RX ring buffer permanently stopped returning any new byte once the DMA's write position caught back up to the read position after exactly one full lap with nothing draining it in between -- the classic write-equals-read full-vs-empty ambiguity of a plain position-pair ring buffer. Switched to monotonic written/read byte counters (wrapped to capacity only when actually indexing into the buffer), which have no such ambiguity regardless of how many laps have happened
- Restarting `rhs_hal_serial_async_tx_dma_start()` on an already-`_async_tx_dma_configure()`'d channel (same configuration, a new transfer) silently never completed after the first call on any backend (RS232 on both boards, RS422, RS485 on BMPLC_XL): the DMA stream/channel wasn't explicitly disabled before re-arming NDTR/M0AR for the next transfer
- RS485 on BMPLC_M: the DE GPIO (PA15) was left at an undefined level after `rhs_hal_serial_init()` (mode configured, level never driven) -- could leave the device's own RS485 driver enabled, blocking/contending with anything the bus tried to send it afterwards; now explicitly driven low (receive) on every init, same guarantee the hardware-DE BMPLC_XL branch already gets for free

### Documentation
- README for `cli`, `loader`, `notification`, `can_open`, `usb_bridge` and for the services layout
- `rhs_hal_serial.h`: documented RX event contract (`rhs_hal_serial_async_rx()` must be called on `RHSHalSerialRxEventData`), and why NoiseError/OverrunError have no HIL regression coverage (no deterministic trigger reachable from a bench without modifying the test harness to deliberately violate the RX contract -- see `TODO.md`)

## [0.0.6] - 2026-06-21
### Added
- New `usb_eth_bridge` service: transparent Layer-2 bridge between USB CDC-Net and physical Ethernet MAC — no IP stack on the device
- New `rhs_hal_cdc_net` module in `rhs_hal_usb`: virtual dispatch table that routes TinyUSB network callbacks (`tud_network_recv_cb`, `tud_network_xmit_cb`, `tud_network_init_cb`) to the currently active USB network backend at runtime, allowing `usb_cdc_net` and `usb_eth_bridge` to coexist in the same binary and be switched dynamically
- MS OS 2.0 BOS descriptor in `usb_cdc_net` for automatic NCM driver binding on Windows 10+

### Documentation
- Added README for `applications/services/net` (module tree, API summary, quick examples)
- Added README for `eth_net`, `usb_cdc_net`, `usb_eth_bridge`
- Added module index table to root README

## [0.0.5] - 2025-09-27
### Added
- New RHS_HAL_I2C support with configuration and initialization
- EEPROM driver with read, write, and erase functionalities with I2C communication
- New module with drivers and RHS_DRIVER_EEPROM configuration option for device templates

## [0.0.4] - 2025-09-20

### Added
- New ethernet network service (`eth_net`) with HTTP and TCP listener support

### Removed
- LWIP network stack dependency 

## [0.0.3] - 2025-09-09

### Added
- Records test suite with comprehensive test coverage
- RHS_TEST_RECORDS configuration option for device templates
- New records_test module for testing record creation, existence checking, and cleanup

## [0.0.2] - 2025-09-08

### Added
- USB CDC and RNDIS support with dual interfaces
- New `usb_cdc_net` service implementation
- Dynamic USB descriptors support
- Global TUSB configuration with string descriptor indices

### Changed
- Refactored USB service architecture: moved from `usb_net` to `usb_cdc_net`
- Updated CMake configuration for enhanced HAL configuration checks
- Improved USB bridge implementation with tinyUSB driver

### Removed
- Old `hal_usb` implementation
- Unused RndisMessage struct and related code
- Legacy USB bridge code

### Fixed
- USB CDC stop hung on STM32F7: the USB clock was disabled before the TinyUSB task ran `tusb_deinit()`, the dwc2 core reset then waited forever
- USB reinitialization issues
- USB bridge restoration functionality

## Previous Changes

### usb bridge

All notable changes to this project will be documented in this file.

## [0.0.1] - 2025-08-21

### Added
- Initial implementation of RHS core check functionality
- `rhs_assert` macro for runtime assertions
- `rhs_crash` macro for controlled system crashes
- `CallContext` structure for error context tracking
- Weak attribute for `rhs_log_save` function to allow custom logging implementation
- Enhanced error handling with custom logging capabilities

### Changed
- `rhs_log_save` function now uses weak linkage for user customization
