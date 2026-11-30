/* usb_bridge RS232 / RS485 / RS422 targets: raw bytes over USB CDC, the UART through rhs_hal_serial.
 * The host sets the UART baud with the CDC line coding. Without RHS_HAL_SERIAL only App mode is available. */
#include "usb_bridge_i.h"
#include "rhs_hal_usb_cdc.h"

#define TAG "usb_bridge_serial"

#define SERIAL_CHUNK CFG_TUD_CDC_RX_BUFSIZE
#define SERIAL_RX_STREAM_SIZE (SERIAL_CHUNK * 8) /**< byte-mode fallback only, see uart_has_dma() */
#define SERIAL_DMA_RX_BUFFER_SIZE 1024

typedef struct
{
#if defined(RHS_HAL_SERIAL)
    RHSHalSerial* serial;
    bool          dma; /**< true: drained via rhs_hal_serial_dma_rx(); false: via rx_stream below */
    RHSStreamBuffer* rx_stream;                          /**< byte-mode only: bytes from the UART RX ISR */
    uint8_t          dma_rx_buffer[SERIAL_DMA_RX_BUFFER_SIZE]; /**< DMA mode only */
#endif
    uint8_t buf[SERIAL_CHUNK];
} UsbBridgeSerial;

static UsbBridgeSerial* serial_ctx(UsbBridge* bridge)
{
    return (UsbBridgeSerial*) bridge->backend_ctx;
}

/*********************************** UART ************************************/

#if defined(RHS_HAL_SERIAL)

/** Whether @p target's UART is drained via DMA (true) or byte-mode interrupts (false). Two unrelated
 * reasons pick byte-mode, and they happen to agree on the same target:
 *
 * 1. RS485 on BMPLC_M has no DMA request mapping at all (UART5 generates none on STM32F103, RM0008; see
 *    rhs_hal_serial.c's rhs_hal_serial_async_rx_dma_start(), which rhs_crash()es on it) -- byte-mode is
 *    the only option there, full stop.
 *
 * 2. RS485 everywhere else (BMPLC_XL has DMA for it) is kept on byte-mode anyway, deliberately, because
 *    byte-mode is the only one of the two that can filter the glitch confirmed on real RS485 hardware:
 *    releasing the DE pin after a transmission leaves the bus briefly undriven while the transceiver's
 *    own disable/enable propagation delay plays out (independent of how tightly software times the GPIO
 *    toggle -- BMPLC_XL's hardware DEM is tighter than BMPLC_M's software-toggled DE, but the transceiver
 *    and bus-bias physics behind the glitch are the same on both), and most RS485 networks bias an
 *    undriven bus toward a low/break level that a UART can sample as a spurious byte with a framing/noise
 *    error. uart_rx_isr() below discards exactly that one flagged byte, because byte-mode's event carries
 *    the error flag for the specific byte it goes with. A DMA callback's event flag covers a whole
 *    just-captured window with no per-byte tag, so it cannot be filtered without risking good bytes
 *    alongside the bad one (see uart_dma_rx_isr()'s comment) -- RS485 is the one target where that glitch
 *    is actually expected, so it is the one target that keeps the precise filter even where DMA exists.
 *
 * RS232/RS422 are full-duplex (no DE pin, no turnaround glitch) and get DMA wherever the board has it,
 * for a third, different reason: confirmed on hardware that a sustained, back-to-back USB OUT stream can
 * starve a byte-mode RX interrupt almost completely under NVIC priority arbitration on BMPLC_M
 * specifically (its USB interrupt has a lower IRQ number than USART3's, so even at equal NVIC priority it
 * always wins ties -- see rhs_hal_usb.c's USB_LP_IRQn comment), losing device->USB bytes at the silicon
 * level before software ever sees them. DMA RX has the peripheral's DMA controller move received bytes
 * into RAM on its own, with no per-byte CPU interrupt involved -- the "new data" interrupt silicon-side
 * only needs to tell software roughly how much is ready, so even if THAT notification is delayed by the
 * same USB priority, no bytes are lost unless the ring wraps before software gets to drain it (uart_read()
 * below polls it directly, not only from that notification, which keeps it draining far more often than
 * the ring could plausibly wrap). BMPLC_XL's own USB interrupt was already at the lowest NVIC priority, so
 * it never had this starvation risk to begin with -- DMA there is free headroom, not a fix for anything. */
static bool uart_has_dma(UsbBridgeTarget target)
{
    return target != UsbBridgeTargetRs485;
}

static void uart_rx_isr(RHSHalSerial* handle, RHSHalSerialRxEvent event, void* context)
{
    UsbBridge* bridge = (UsbBridge*) context;
    if (event & RHSHalSerialRxEventData)
    {
        // Always read: this is also what completes the hardware's overrun/noise/framing error-flag
        // clear sequence (see rhs_hal_serial.h's RHSHalSerialRxEventData doc comment), regardless of
        // whether the byte itself gets kept below.
        uint8_t data = rhs_hal_serial_async_rx(handle);
        if (event & (RHSHalSerialRxEventFrameError | RHSHalSerialRxEventNoiseError))
        {
            // A byte delivered alongside a framing/noise error is unreliable, not a real frame --
            // confirmed on hardware for RS485: releasing the DE pin after a transmission leaves the
            // bus briefly undriven while the transceiver itself switches (its own disable/enable
            // propagation delay, independent of how promptly software toggles the GPIO), and most
            // RS485 networks bias an undriven bus toward a low/break level, which a UART can sample
            // as a spurious byte (typically 0x00) with a bad frame. Count it as a device error and
            // drop it instead of forwarding noise to the host.
            bridge->st.device_errors++;
            return;
        }
        if (rhs_stream_buffer_send(serial_ctx(bridge)->rx_stream, &data, 1, 0) != 1)
        {
            bridge->st.device_rx_drops++;
        }
        usb_bridge_notify(bridge, UsbBridgeEvtDeviceRx);
    }
}

static void uart_dma_rx_isr(RHSHalSerial* handle, RHSHalSerialRxEvent event, uint16_t data_len, void* context)
{
    UNUSED(handle);
    UNUSED(data_len);
    // Unlike byte mode above, a FrameError/NoiseError reported here cannot be tied to one specific
    // byte: the DMA controller has already written everything received since the last callback
    // straight into dma_rx_buffer by the time this runs, with no per-byte error tag kept alongside it.
    // Only counted, not filtered -- there is no way to pick out just the bad byte without risking
    // discarding good ones around it.
    if (event & (RHSHalSerialRxEventFrameError | RHSHalSerialRxEventNoiseError))
    {
        ((UsbBridge*) context)->st.device_errors++;
    }
    // Bytes are already in dma_rx_buffer (the DMA controller put them there); this only needs to wake
    // the worker thread so uart_read() pulls them out via rhs_hal_serial_dma_rx() -- see uart_has_dma().
    usb_bridge_notify((UsbBridge*) context, UsbBridgeEvtDeviceRx);
}

static RHSHalSerialId uart_id(UsbBridgeTarget target)
{
    switch (target)
    {
    case UsbBridgeTargetRs485:
        return RHSHalSerialIdRS485;
    case UsbBridgeTargetRs422:
        return RHSHalSerialIdRS422;
    default:
        return RHSHalSerialIdRS232;
    }
}

static void uart_start(UsbBridge* bridge)
{
    UsbBridgeSerial* serial = serial_ctx(bridge);
    RHSHalSerialId   id     = uart_id(bridge->cfg.target);
    serial->dma             = uart_has_dma(bridge->cfg.target);
    serial->serial          = rhs_hal_serial_init(id, bridge->st.baudrate);
    if (serial->dma)
    {
        rhs_hal_serial_async_rx_dma_configure(serial->serial, uart_dma_rx_isr, bridge);
        rhs_hal_serial_async_rx_dma_start(serial->serial, serial->dma_rx_buffer, sizeof(serial->dma_rx_buffer));
    }
    else
    {
        rhs_hal_serial_async_rx_start(serial->serial, uart_rx_isr, bridge);
    }
}

static void uart_stop(UsbBridge* bridge)
{
    UsbBridgeSerial* serial = serial_ctx(bridge);
    if (serial->serial != NULL)
    {
        rhs_hal_serial_deinit(serial->serial);
        serial->serial = NULL;
    }
}

static void uart_write(UsbBridge* bridge, const uint8_t* data, size_t len)
{
    UsbBridgeSerial* serial = serial_ctx(bridge);
    while (len > 0)
    {
        uint16_t chunk = len > UINT16_MAX ? UINT16_MAX : (uint16_t) len;
        rhs_hal_serial_tx(serial->serial, data, chunk);
        bridge->st.device_tx += chunk;
        data += chunk;
        len -= chunk;
    }
}

static void uart_read(UsbBridge* bridge)
{
    UsbBridgeSerial* serial = serial_ctx(bridge);
    size_t           len;
    if (serial->dma)
    {
        while ((len = rhs_hal_serial_dma_rx(serial->serial, serial->buf, sizeof(serial->buf))) > 0)
        {
            bridge->st.device_rx += len;
            usb_bridge_cdc_write(bridge, serial->buf, len);
            bridge->st.usb_tx += len;
            usb_bridge_app_deliver_data(bridge, UsbBridgePortDevice, serial->buf, len);
        }
    }
    else
    {
        while ((len = rhs_stream_buffer_receive(serial->rx_stream, serial->buf, sizeof(serial->buf), 0)) > 0)
        {
            bridge->st.device_rx += len;
            usb_bridge_cdc_write(bridge, serial->buf, len);
            bridge->st.usb_tx += len;
            usb_bridge_app_deliver_data(bridge, UsbBridgePortDevice, serial->buf, len);
        }
    }
}

#endif

/*********************************** BACKEND ************************************/

static const char* serial_unsupported(UsbBridgeTarget target, UsbBridgeMode mode)
{
#if defined(RHS_HAL_SERIAL)
    UNUSED(mode);
#if !defined(BMPLC_M)
    // rhs_hal_serial_init() rhs_crash()es on RHSHalSerialIdRS422 on every board but BMPLC_M
    // (rhs_hal_serial.h/.c) -- reject it here instead of letting uart_start() crash the board.
    if (target == UsbBridgeTargetRs422)
    {
        return "not supported on this board: RS422 only exists on BMPLC_M";
    }
#else
    UNUSED(target);
#endif
    return NULL;
#else
    UNUSED(target);
    return mode == UsbBridgeModeApp ? NULL : "not supported on this board: no UART (RHS_HAL_SERIAL), only app mode";
#endif
}

static void serial_backend_start(UsbBridge* bridge)
{
    UsbBridgeSerial* serial = calloc(1, sizeof(UsbBridgeSerial));
    bridge->backend_ctx     = serial;

#if defined(RHS_HAL_SERIAL)
    if (usb_bridge_has_device(bridge))
    {
        uart_start(bridge);
        if (!serial->dma)
        {
            serial->rx_stream = rhs_stream_buffer_alloc(SERIAL_RX_STREAM_SIZE, 1);
        }
    }
#endif
    usb_bridge_cdc_start(bridge);
}

static void serial_backend_stop(UsbBridge* bridge)
{
    UsbBridgeSerial* serial = serial_ctx(bridge);
    usb_bridge_cdc_stop(bridge);
#if defined(RHS_HAL_SERIAL)
    uart_stop(bridge);
    if (serial->rx_stream != NULL)
    {
        rhs_stream_buffer_free(serial->rx_stream);
    }
#endif
    free(serial);
    bridge->backend_ctx = NULL;
}

static void serial_on_events(UsbBridge* bridge, uint32_t events)
{
    UsbBridgeSerial* serial = serial_ctx(bridge);

    if (events & UsbBridgeEvtLineCoding)
    {
        uint32_t baudrate = rhs_hal_cdc_get_port_settings()->bit_rate;
        if (baudrate != 0 && baudrate != bridge->st.baudrate)
        {
            bridge->st.baudrate = baudrate;
#if defined(RHS_HAL_SERIAL)
            if (usb_bridge_has_device(bridge))
            {
                uart_stop(bridge);
                uart_start(bridge);
            }
#endif
            RHS_LOG_I(TAG, "Baudrate %lu", (unsigned long) baudrate);
        }
    }
#if defined(RHS_HAL_SERIAL)
    if (events & UsbBridgeEvtDeviceRx)
    {
        uart_read(bridge);
    }
#endif
    if (events & UsbBridgeEvtUsbRx)
    {
        int32_t len;
        while ((len = rhs_hal_cdc_receive(serial->buf, sizeof(serial->buf))) > 0)
        {
            bridge->st.usb_rx += (uint32_t) len;
#if defined(RHS_HAL_SERIAL)
            if (usb_bridge_has_device(bridge))
            {
                uart_write(bridge, serial->buf, (size_t) len);
                // A sustained host write stream can keep this loop going for as long as the host keeps
                // feeding it -- draining device RX here too, once per USB chunk, keeps it flowing
                // regardless of how long the USB side keeps this loop busy (belt-and-suspenders on top of
                // DMA RX's own silicon-level capture, see uart_has_dma(); the one channel without DMA,
                // RS485 on BMPLC_M, still depends on this call actually running promptly). Guarded by the
                // same has_device() as uart_write() above -- in App mode there is no serial->serial /
                // rx_stream at all (serial_backend_start() never allocates them), so calling this
                // unconditionally crashed on a NULL dereference the first time any App-mode echo test
                // exercised this loop.
                uart_read(bridge);
            }
#endif
            usb_bridge_app_deliver_data(bridge, UsbBridgePortUsb, serial->buf, (size_t) len);
        }
    }
}

static void serial_app_send(UsbBridge* bridge, uint8_t to, const uint8_t* data, size_t len)
{
    if (to & UsbBridgePortUsb)
    {
        usb_bridge_cdc_write(bridge, data, len);
        bridge->st.usb_tx += len;
    }
#if defined(RHS_HAL_SERIAL)
    if (to & UsbBridgePortDevice)
    {
        uart_write(bridge, data, len);
    }
#endif
}

const UsbBridgeBackend usb_bridge_serial_backend = {
    .unsupported = serial_unsupported,
    .start     = serial_backend_start,
    .stop      = serial_backend_stop,
    .on_events = serial_on_events,
    .app_send  = serial_app_send,
};
