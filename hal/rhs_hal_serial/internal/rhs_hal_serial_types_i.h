#pragma once
#include "rhs_hal_gpio.h"

#if defined(BMPLC_XL)
#    include "stm32f7xx_ll_usart.h"
#elif defined(BMPLC_M)
#    include "stm32f1xx_ll_usart.h"
#endif

struct RHSHalSerial
{
    /* Raw instance pointer, not a HAL UART_HandleTypeDef -- everything else in this module
     * (TX/RX/DMA) is already LL-only; the HAL handle would only have added its own gState/
     * RxState/ErrorCode/Lock bookkeeping that nothing here reads. */
    USART_TypeDef* instance;
    RHSGpioPin     de_pin; /**< direction-control (DE) pin; {0} if this channel has none */

    uint8_t* buffer_rx_ptr;      /**< DMA RX ring buffer base; NULL in byte (non-DMA) RX mode */
    size_t   buffer_rx_capacity; /**< ring buffer size in bytes; set by *_async_rx_dma_start() */

    /* Monotonic (never wrapped to buffer_rx_capacity) running totals, not raw ring positions --
     * deliberately NOT "position mod capacity" the way an index normally would be. A plain
     * write-position/read-position pair cannot tell "the ring is completely full" apart from
     * "the ring is completely empty": both leave write == read. That ambiguity is exactly what
     * made rhs_hal_serial_dma_rx() permanently stop returning any bytes after exactly one full
     * lap of the ring with no read in between -- confirmed on hardware via a sustained-volume
     * HIL test (more than one buffer_rx_capacity's worth of continuous traffic): the first lap
     * drained fine, every byte after the first exact wrap silently vanished. Monotonic counters
     * (mod capacity only at the point of actually indexing into buffer_rx_ptr) have no such
     * ambiguity -- `written - read` is the true unread count regardless of how many laps have
     * happened, for as long as that gap never exceeds SIZE_MAX (a backlog many orders of
     * magnitude past anything this ring is sized for). */
    size_t buffer_rx_written;  /**< total bytes the DMA has ever written into the ring */
    size_t buffer_rx_read;     /**< total bytes rhs_hal_serial_dma_rx() has ever copied out */
    size_t buffer_rx_last_pos; /**< last raw DMA write position (mod capacity) seen, so the next
                                     call can compute how far it has moved since -- see
                                     rhs_hal_serial_dma_rx_bytes_available(). */

    bool enabled;

    RHSHalSerialAsyncRxCallback rx_byte_callback;
    RHSHalSerialAsyncTxCallback tx_byte_callback;
    RHSHalSerialDmaRxCallback   rx_dma_callback;
    RHSHalSerialDMATxCallback   tx_dma_callback;

    void* rx_context;
    void* tx_context;
};

/** Advances buffer_rx_written by how far the DMA's write position has moved (mod
 * buffer_rx_capacity) since the previous call, from `dma_remaining` (the DMA peripheral's own
 * remaining-count register, counting down from buffer_rx_capacity), and returns that delta --
 * the value a DMA RX backend passes as RHSHalSerialDmaRxCallback's data_len ("bytes newly
 * available since the last callback", literally). Does not touch buffer_rx_read: pulling the
 * bytes out (and advancing that) is rhs_hal_serial_dma_rx()'s job, called later by the
 * consumer in response to that callback. */
size_t rhs_hal_serial_dma_rx_bytes_available(RHSHalSerial* serial, size_t dma_remaining);
