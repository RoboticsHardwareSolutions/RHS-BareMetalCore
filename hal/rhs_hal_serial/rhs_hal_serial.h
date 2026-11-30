#pragma once
#include "stdint.h"
#include "stdbool.h"
#include "stddef.h"

typedef struct RHSHalSerial RHSHalSerial;

#define RHS_HAL_SERIAL_DMA_BUFFER_SIZE (1024u)

/** UART channels. RHSHalSerialIdRS422 exists in this enum on every platform, including
 * BMPLC_XL where the hardware doesn't have it at all -- rhs_hal_serial_init() (and every
 * other entry point) rhs_crash()es on it there instead of this being a compile error. */
typedef enum
{
    RHSHalSerialIdRS232,
    RHSHalSerialIdRS485,
    RHSHalSerialIdRS422,
    RHSHalSerialIdMax,
} RHSHalSerialId;

/** Serial RX events */
typedef enum
{
    /** New data available. The handler MUST call rhs_hal_serial_async_rx() (byte RX mode)
     * when this bit is set -- besides fetching the byte, that read is also what completes
     * the hardware's overrun/noise/framing error-flag clear sequence (see
     * RHSHalSerialRxEventOverrunError below): on this family ORE/NE/FE/PE cannot be set
     * without this bit also being set in the same event, so no separate DR read is ever
     * needed for them. */
    RHSHalSerialRxEventData = (1 << 0),
    /** Bus idle detected. */
    RHSHalSerialRxEventIdle = (1 << 1),
    /** Framing Error: incorrect frame detected. Cleared as a side effect of the Data
     * handler's DR read -- see RHSHalSerialRxEventData. */
    RHSHalSerialRxEventFrameError = (1 << 2),
    /** Noise Error: the UART's oversampling disagreed on a bit's value (majority vote still
     * used, this just flags the sample as uncertain) -- genuine electrical noise, or a baud
     * mismatch subtle enough to misalign sampling without also tripping FrameError. No
     * deterministic way to trigger this from a clean bench HIL setup (nothing purely digital,
     * like a second board's own precisely-clocked UART, reproduces real noise on demand) --
     * no HIL regression test exists for it, same reasoning as OverrunError below. Cleared the
     * same way as FrameError. */
    RHSHalSerialRxEventNoiseError = (1 << 3),
    /** Overrun Error: a new byte finished arriving (RXNE) before the previous one was read
     * out of the data register -- byte (non-DMA) RX mode only; in DMA mode the peripheral
     * itself keeps draining the data register on every RXNE, so this can only happen if the
     * DMA transfer itself falls behind the UART, which doesn't happen at any baud this family
     * supports. No deterministic way to trigger this from a HIL bench either: forcing it
     * requires the RX ISR to not read the data register for at least one full byte time,
     * which isn't reachable through the public API without deliberately violating
     * RHSHalSerialRxEventData's own contract below -- no HIL regression test exists for it.
     * Cleared the same way as FrameError. */
    RHSHalSerialRxEventOverrunError = (1 << 4),
} RHSHalSerialRxEvent;

/** Frame data bits -- only the widths rhs_hal_serial's backends actually implement. */
typedef enum
{
    RHSHalSerialDataBits7,
    RHSHalSerialDataBits8,
    RHSHalSerialDataBits9,
} RHSHalSerialDataBits;

typedef enum
{
    RHSHalSerialParityNone,
    RHSHalSerialParityEven,
    RHSHalSerialParityOdd,
} RHSHalSerialParity;

typedef enum
{
    RHSHalSerialStopBits1,
    RHSHalSerialStopBits2,
} RHSHalSerialStopBits;

/** Direction for channels with a half-duplex transceiver direction pin (RS485 DE).
 * No-op on channels without one (RS232, RS422). */
typedef enum
{
    RHSHalSerialDirectionTx,
    RHSHalSerialDirectionRx,
} RHSHalSerialDirection;

/** Transmit callback
 *
 * @warning    Callback will be called in interrupt context, ensure thread
 *             safety on your side.
 * @param      serial   Serial handle
 * @param      context  Callback context provided earlier
 */
typedef void (*RHSHalSerialAsyncTxCallback)(RHSHalSerial* serial, void* context);

/** DMA transmit-complete callback -- same interrupt-context warning as
 * RHSHalSerialAsyncTxCallback. */
typedef void (*RHSHalSerialDMATxCallback)(RHSHalSerial* serial, void* context);

/** Receive callback -- same interrupt-context warning as RHSHalSerialAsyncTxCallback.
 * @param event RHSHalSerialRxEvent bitmask
 */
typedef void (*RHSHalSerialAsyncRxCallback)(RHSHalSerial* serial, RHSHalSerialRxEvent event, void* context);

/** DMA receive callback -- same interrupt-context warning as RHSHalSerialAsyncTxCallback.
 * @param data_len  bytes newly available since the last callback -- pull them out with
 *                  rhs_hal_serial_dma_rx(), which is what actually advances the read position.
 */
typedef void (*RHSHalSerialDmaRxCallback)(RHSHalSerial*       serial,
                                          RHSHalSerialRxEvent event,
                                          uint16_t            data_len,
                                          void*               context);

/** Starts the channel with 8N1 framing at `baud`. Use rhs_hal_serial_configure_framing()
 * afterwards for anything else. Returns NULL (does not crash) if the backend failed to open
 * at this baud/config -- callers must check. */
RHSHalSerial* rhs_hal_serial_init(RHSHalSerialId id, uint32_t baud);

void rhs_hal_serial_deinit(RHSHalSerial* serial);

/** Reconfigures data bits/parity/stop bits. rhs_hal_serial_init() leaves the channel at 8N1
 * until this is called. */
void rhs_hal_serial_configure_framing(RHSHalSerial*        serial,
                                       RHSHalSerialDataBits data_bits,
                                       RHSHalSerialParity   parity,
                                       RHSHalSerialStopBits stop_bits);

/** Explicit half-duplex direction control (e.g. RS485 DE) -- no-op on channels with no
 * direction pin. rhs_hal_serial_tx() already calls this internally around its own transfer;
 * call it directly only when driving rhs_hal_serial_async_tx_dma_start() yourself. */
void rhs_hal_serial_enable_direction(RHSHalSerial* serial, RHSHalSerialDirection direction);
void rhs_hal_serial_disable_direction(RHSHalSerial* serial, RHSHalSerialDirection direction);

/** Transmits data in semi-blocking mode.
 *
 * Fills transmission pipe with data, returns as soon as all bytes from buffer
 * are in the pipe.
 *
 * @return  false if a byte wasn't accepted (TXE) within a bounded timeout -- a hardware
 *          fault on this UART, not a normal condition -- instead of hanging forever with
 *          the scheduler suspended.
 */
bool rhs_hal_serial_tx(RHSHalSerial* serial, const uint8_t* buffer, uint16_t buffer_size);

void rhs_hal_serial_async_tx_dma_configure(RHSHalSerial* serial, RHSHalSerialDMATxCallback callback, void* context);

void rhs_hal_serial_async_tx_dma_start(RHSHalSerial* serial, const uint8_t* buffer, uint16_t buffer_size);

void rhs_hal_serial_async_rx_start(RHSHalSerial* serial, RHSHalSerialAsyncRxCallback callback, void* context);

/** Must be called from IRQ context, in response to RHSHalSerialRxEventData. */
uint8_t rhs_hal_serial_async_rx(RHSHalSerial* serial);

void rhs_hal_serial_async_rx_dma_configure(RHSHalSerial* serial, RHSHalSerialDmaRxCallback callback, void* context);

void rhs_hal_serial_async_rx_dma_start(RHSHalSerial* serial, uint8_t* buffer, uint16_t buffer_size);

/** Pulls up to `len` bytes out of the DMA RX ring buffer into `data`, advancing the internal
 * read position by exactly what was copied. Call in response to RHSHalSerialDmaRxCallback.
 * @return number of bytes actually copied (0..len)
 */
size_t rhs_hal_serial_dma_rx(RHSHalSerial* serial, uint8_t* data, size_t len);
