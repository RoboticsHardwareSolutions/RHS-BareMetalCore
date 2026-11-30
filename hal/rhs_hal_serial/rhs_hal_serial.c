#include "stdbool.h"
#include "string.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "rhs.h"
#include "rhs_hal.h"
#include "hal_rs232.h"
#include "hal_rs485.h"
#include "hal_rs422.h"

#if defined(BMPLC_XL)
#    include "stm32f7xx_ll_usart.h"
#    define RHS_INTERFACE_RS232 USART3
#    define RHS_INTERRUPT_RS232 RHSHalInterruptIdUsart3
#    define RHS_DMA_TX_RS232 RHSHalInterruptIdDMA1Stream3
#    define RHS_DMA_RX_RS232 RHSHalInterruptIdDMA1Stream1
#    define RHS_INTERFACE_RS485 USART6
#    define RHS_INTERRUPT_RS485 RHSHalInterruptIdUsart6
#    define RHS_DMA_TX_RS485 RHSHalInterruptIdDMA2Stream6
#    define RHS_DMA_RX_RS485 RHSHalInterruptIdDMA2Stream1
    /* RS422 does not exist on BMPLC_XL at all -- no RHS_INTERFACE_RS422/RHS_INTERRUPT_RS422
     * here, matching rhs_hal_serial.h's RHSHalSerialId guard. */
#elif defined(BMPLC_M)
#    include "stm32f1xx_ll_usart.h"
#    define RHS_INTERFACE_RS232 USART3
#    define RHS_INTERRUPT_RS232 RHSHalInterruptIdUsart3
#    define RHS_DMA_TX_RS232 RHSHalInterruptIdDMA1Channel2
#    define RHS_DMA_RX_RS232 RHSHalInterruptIdDMA1Channel3
#    define RHS_INTERFACE_RS485 UART5
#    define RHS_INTERRUPT_RS485 RHSHalInterruptIdUart5
    /* No RHS_DMA_*_RS485 here: UART5 does not generate DMA requests on STM32F103 at all
     * (RM0008's DMA1/DMA2 request-mapping tables only cover USART1/2/3 and UART4) -- RS485
     * stays IRQ-only on this platform, not a TODO. */
#    define RHS_INTERFACE_RS422 UART4
#    define RHS_INTERRUPT_RS422 RHSHalInterruptIdUart4
#    define RHS_DMA_TX_RS422 RHSHalInterruptIdDMA2Channel5
#    define RHS_DMA_RX_RS422 RHSHalInterruptIdDMA2Channel3
#else
#    error "Not implemented Serial for this platform"
#endif

#include "rhs_hal_serial_types_i.h"

#define RHS_HAL_SERIAL_TX_TIMEOUT_MS 1000u

static RHSHalSerial rhs_hal_serial[RHSHalSerialIdMax] = {0};

static RHSHalSerialId rhs_hal_serial_get_id(RHSHalSerial* serial)
{
    rhs_assert(serial != NULL);
    for (uint32_t i = 0; i < RHSHalSerialIdMax; i++)
    {
        if (serial == &rhs_hal_serial[i])
            return (RHSHalSerialId) i;
    }
    rhs_crash("No serial handle");
}

/** Single copy of the RS422-doesn't-exist-here crash string, called from every entry point's
 * RS422 case on platforms without it -- avoids repeating the literal (and its flash cost) at
 * each of the 7 call sites. */
static void rhs_hal_serial_rs422_unsupported(void)
{
    rhs_crash("Not supported: RS422 does not exist on this platform");
}

/*********************************** SERIAL INIT ************************************/

RHSHalSerial* rhs_hal_serial_init(RHSHalSerialId id, uint32_t baud)
{
    rhs_assert(id < RHSHalSerialIdMax);
    rhs_assert(rhs_hal_serial[id].enabled == false);

    RHSHalSerial* serial = &rhs_hal_serial[id];
    memset(serial, 0, sizeof(*serial));

    LL_USART_InitTypeDef init = {0};
    init.BaudRate             = baud;
    init.DataWidth            = LL_USART_DATAWIDTH_8B;
    init.StopBits             = LL_USART_STOPBITS_1;
    init.Parity               = LL_USART_PARITY_NONE;
    init.TransferDirection    = LL_USART_DIRECTION_TX_RX;
    init.HardwareFlowControl  = LL_USART_HWCONTROL_NONE;
    init.OverSampling         = LL_USART_OVERSAMPLING_16;

    ErrorStatus status = ERROR;
    switch (id)
    {
    case RHSHalSerialIdRS232:
        rhs_hal_rs232_init();
        serial->instance = RHS_INTERFACE_RS232;
        status            = LL_USART_Init(serial->instance, &init);
        break;
    case RHSHalSerialIdRS485:
        rhs_hal_rs485_init();
        serial->instance = RHS_INTERFACE_RS485;
        status            = LL_USART_Init(serial->instance, &init);
#if defined(BMPLC_XL)
        /* USART6_DE is wired as a dedicated AF pin on this board (hal_rs485.c's init), and
         * DEM (CR3) is a USART-peripheral feature independent of whichever software path
         * triggers a transmission -- it asserts/releases DE in hardware around every
         * transmission with no HAL/software involvement needed, so serial->de_pin stays
         * {0} and rhs_hal_serial_enable_direction()/disable_direction() are no-ops here. */
        if (status == SUCCESS)
        {
            LL_USART_SetDESignalPolarity(serial->instance, LL_USART_DE_POLARITY_HIGH);
            LL_USART_EnableDEMode(serial->instance);
        }
#elif defined(BMPLC_M)
        /* STM32F103 UART5 has no hardware DE-assertion feature -- DE is a plain GPIO
         * (PA15) toggled manually around rhs_hal_serial_tx() via the direction API.
         * rhs_hal_rs485_init() only configures the pin's MODE (push-pull output); it does not
         * touch ODR, so the pin's level after a fresh init is whatever it happened to be
         * before (board reset default, or leftover from a previous session) -- NOT
         * guaranteed low. Confirmed on hardware: left at a stray high level, the device's own
         * driver stays enabled and contends with/blocks the bench adapter's transmission, so
         * almost nothing the bench sends ever reaches this channel's RX. Drive it low
         * explicitly here so every init() leaves the channel in receive mode by default,
         * exactly like the hardware-DE XL branch above already guarantees for free. */
        serial->de_pin = (RHSGpioPin) {.port = GPIOA, .pin = LL_GPIO_PIN_15};
        rhs_hal_serial_disable_direction(serial, RHSHalSerialDirectionTx);
#endif
        break;
    case RHSHalSerialIdRS422:
#if defined(BMPLC_M)
        rhs_hal_rs422_init();
        serial->instance = RHS_INTERFACE_RS422;
        status            = LL_USART_Init(serial->instance, &init);
#else
        rhs_hal_serial_rs422_unsupported();
#endif
        break;
    case RHSHalSerialIdMax:
    default:
        rhs_crash("No serial id");
    }

    if (status != SUCCESS)
    {
        return NULL;
    }
    LL_USART_Enable(serial->instance);
    serial->enabled = true;
    return serial;
}

void rhs_hal_serial_deinit(RHSHalSerial* serial)
{
    RHSHalSerialId id = rhs_hal_serial_get_id(serial);
    rhs_assert(serial->enabled == true);
    switch (id)
    {
    case RHSHalSerialIdRS232:
        rhs_hal_rs232_async_tx_dma_stop();
        rhs_hal_rs232_async_rx_dma_stop();
        rhs_hal_interrupt_set_isr(RHS_DMA_RX_RS232, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHS_DMA_TX_RS232, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHS_INTERRUPT_RS232, NULL, NULL);
        break;
    case RHSHalSerialIdRS485:
#if defined(BMPLC_XL)
        rhs_hal_rs485_async_tx_dma_stop();
        rhs_hal_rs485_async_rx_dma_stop();
        rhs_hal_interrupt_set_isr(RHS_DMA_RX_RS485, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHS_DMA_TX_RS485, NULL, NULL);
#endif
        rhs_hal_interrupt_set_isr(RHS_INTERRUPT_RS485, NULL, NULL);
        break;
    case RHSHalSerialIdRS422:
#if defined(BMPLC_M)
        rhs_hal_rs422_async_tx_dma_stop();
        rhs_hal_rs422_async_rx_dma_stop();
        rhs_hal_interrupt_set_isr(RHS_DMA_RX_RS422, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHS_DMA_TX_RS422, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHS_INTERRUPT_RS422, NULL, NULL);
#else
        rhs_hal_serial_rs422_unsupported();
#endif
        break;
    case RHSHalSerialIdMax:
    default:
        rhs_crash("No serial id");
    }
    LL_USART_DeInit(serial->instance);
    serial->enabled = false;
}

void rhs_hal_serial_configure_framing(RHSHalSerial*        serial,
                                       RHSHalSerialDataBits data_bits,
                                       RHSHalSerialParity   parity,
                                       RHSHalSerialStopBits stop_bits)
{
    rhs_assert(serial);
    rhs_assert(serial->enabled == true);
    /* 9 data bits leaves no room for a parity bit within the frame; 7 is only meaningful
     * with parity enabled (7 data + 1 parity = the same 8-bit DataWidth register value as
     * plain 8N1 -- this family has no separate 7-bit-wide USART mode). */
    rhs_assert(!(data_bits == RHSHalSerialDataBits9 && parity != RHSHalSerialParityNone));
    rhs_assert(!(data_bits == RHSHalSerialDataBits7 && parity == RHSHalSerialParityNone));

    uint32_t ll_data_width;
    switch (data_bits)
    {
    case RHSHalSerialDataBits7:
    case RHSHalSerialDataBits8:
        ll_data_width = LL_USART_DATAWIDTH_8B;
        break;
    case RHSHalSerialDataBits9:
        ll_data_width = LL_USART_DATAWIDTH_9B;
        break;
    default:
        rhs_crash("bad data bits");
    }
    uint32_t ll_parity;
    switch (parity)
    {
    case RHSHalSerialParityNone:
        ll_parity = LL_USART_PARITY_NONE;
        break;
    case RHSHalSerialParityEven:
        ll_parity = LL_USART_PARITY_EVEN;
        break;
    case RHSHalSerialParityOdd:
        ll_parity = LL_USART_PARITY_ODD;
        break;
    default:
        rhs_crash("bad parity");
    }
    uint32_t ll_stop_bits;
    switch (stop_bits)
    {
    case RHSHalSerialStopBits1:
        ll_stop_bits = LL_USART_STOPBITS_1;
        break;
    case RHSHalSerialStopBits2:
        ll_stop_bits = LL_USART_STOPBITS_2;
        break;
    default:
        rhs_crash("bad stop bits");
    }

    /* DataWidth/Parity/StopBits are documented as "modifiable afterwards" via these unitary
     * setters (see LL_USART_InitTypeDef's own field comments) -- no need to re-run the full
     * LL_USART_Init() and rebuild a baud rate we don't keep cached. Still bracket with
     * disable/enable rather than writing CR1/CR2 live: simpler to reason about than checking
     * which of these specific bits this family allows changing while UE=1. */
    LL_USART_Disable(serial->instance);
    LL_USART_SetDataWidth(serial->instance, ll_data_width);
    LL_USART_SetParity(serial->instance, ll_parity);
    LL_USART_SetStopBitsLength(serial->instance, ll_stop_bits);
    LL_USART_Enable(serial->instance);
}

void rhs_hal_serial_enable_direction(RHSHalSerial* serial, RHSHalSerialDirection direction)
{
    rhs_assert(serial);
    if (serial->de_pin.port == NULL)
        return;
    rhs_hal_gpio_write(&serial->de_pin, direction == RHSHalSerialDirectionTx);
}

void rhs_hal_serial_disable_direction(RHSHalSerial* serial, RHSHalSerialDirection direction)
{
    rhs_assert(serial);
    if (serial->de_pin.port == NULL)
        return;
    rhs_hal_gpio_write(&serial->de_pin, direction != RHSHalSerialDirectionTx);
}

/*********************************** SERIAL TX ************************************/
bool rhs_hal_serial_tx(RHSHalSerial* serial, const uint8_t* buffer, uint16_t buffer_size)
{
    rhs_assert(serial);
    rhs_assert(serial->enabled == true);
    if (LL_USART_IsEnabled(serial->instance) == 0)
        return false;

    rhs_hal_serial_enable_direction(serial, RHSHalSerialDirectionTx);

    bool     ok       = true;
    uint32_t deadline = rhs_get_tick() + RHS_HAL_SERIAL_TX_TIMEOUT_MS;

    vTaskSuspendAll();
    while (buffer_size > 0)
    {
        while (!LL_USART_IsActiveFlag_TXE(serial->instance))
        {
            if ((int32_t) (rhs_get_tick() - deadline) >= 0)
            {
                ok = false;
                break;
            }
        }
        if (!ok)
            break;
        LL_USART_TransmitData8(serial->instance, *buffer);

        buffer++;
        buffer_size--;
    }
    xTaskResumeAll();

    /* Only channels with a direction pin need to hold it until the last bit has actually
     * left the shift register (TC), not just been handed to TDR (TXE) -- releasing DE one
     * byte-time early would clip the tail of the last byte on the bus. */
    if (ok && serial->de_pin.port != NULL)
    {
        while (!LL_USART_IsActiveFlag_TC(serial->instance))
        {
            if ((int32_t) (rhs_get_tick() - deadline) >= 0)
            {
                ok = false;
                break;
            }
        }
    }

    rhs_hal_serial_disable_direction(serial, RHSHalSerialDirectionTx);
    return ok;
}

void rhs_hal_serial_async_tx_dma_configure(RHSHalSerial* serial, RHSHalSerialDMATxCallback callback, void* context)
{
    RHSHalSerialId id       = rhs_hal_serial_get_id(serial);
    serial->tx_dma_callback = callback;
    serial->tx_context      = context;
    switch (id)
    {
    case RHSHalSerialIdRS232:
        rhs_hal_interrupt_set_isr(RHS_DMA_TX_RS232, rhs_hal_rs232_tx_irq_callback, serial);
        rhs_hal_rs232_async_tx_dma_configure();
        break;
    case RHSHalSerialIdRS485:
#if defined(BMPLC_M)
        rhs_crash("Not supported: UART5 has no DMA on this platform (RM0008)");
#else
        rhs_hal_interrupt_set_isr(RHS_DMA_TX_RS485, rhs_hal_rs485_tx_irq_callback, serial);
        rhs_hal_rs485_async_tx_dma_configure();
#endif
        break;
    case RHSHalSerialIdRS422:
#if defined(BMPLC_M)
        rhs_hal_interrupt_set_isr(RHS_DMA_TX_RS422, rhs_hal_rs422_tx_irq_callback, serial);
        rhs_hal_rs422_async_tx_dma_configure();
#else
        rhs_hal_serial_rs422_unsupported();
#endif
        break;
    case RHSHalSerialIdMax:
    default:
        rhs_crash("No serial id");
    }
}

void rhs_hal_serial_async_tx_dma_start(RHSHalSerial* serial, const uint8_t* buffer, uint16_t buffer_size)
{
    RHSHalSerialId id        = rhs_hal_serial_get_id(serial);
    serial->tx_byte_callback = NULL;
    switch (id)
    {
    case RHSHalSerialIdRS232:
        rhs_hal_rs232_async_tx_dma_start(buffer, buffer_size);
        break;
    case RHSHalSerialIdRS485:
#if defined(BMPLC_M)
        rhs_crash("Not supported: UART5 has no DMA on this platform (RM0008)");
#else
        rhs_hal_rs485_async_tx_dma_start(buffer, buffer_size);
#endif
        break;
    case RHSHalSerialIdRS422:
#if defined(BMPLC_M)
        rhs_hal_rs422_async_tx_dma_start(buffer, buffer_size);
#else
        rhs_hal_serial_rs422_unsupported();
#endif
        break;
    case RHSHalSerialIdMax:
    default:
        rhs_crash("No serial id");
    }
}

/*********************************** SERIAL RX ************************************/

void rhs_hal_serial_async_rx_start(RHSHalSerial* serial, RHSHalSerialAsyncRxCallback callback, void* context)
{
    RHSHalSerialId id = rhs_hal_serial_get_id(serial);
    rhs_assert(serial->enabled == true);
    rhs_assert(callback);

    serial->rx_byte_callback = callback;
    serial->rx_dma_callback  = NULL;
    serial->rx_context       = context;

    switch (id)
    {
    case RHSHalSerialIdRS232:
        LL_USART_EnableIT_RXNE(RHS_INTERFACE_RS232);
        // Highest (-> NVIC priority 7, see rhs_hal_interrupt.h): on BMPLC_M this ties with USB_LP_IRQn
        // (lowered to 7 in rhs_hal_usb.c for the same reason) instead of losing to it outright at the
        // default Normal level -- confirmed on hardware that a sustained USB OUT stream could otherwise
        // starve this interrupt almost completely (see usb_bridge_serial.c's device->USB path).
        rhs_hal_interrupt_set_isr_ex(RHS_INTERRUPT_RS232, RHSHalInterruptPriorityHighest, rhs_hal_rs232_irq_callback, serial);
        break;
    case RHSHalSerialIdRS485:
        LL_USART_EnableIT_RXNE(RHS_INTERFACE_RS485);
        rhs_hal_interrupt_set_isr_ex(RHS_INTERRUPT_RS485, RHSHalInterruptPriorityHighest, rhs_hal_rs485_rx_irq_callback, serial);
        break;
    case RHSHalSerialIdRS422:
#if defined(BMPLC_M)
        LL_USART_EnableIT_RXNE(RHS_INTERFACE_RS422);
        rhs_hal_interrupt_set_isr_ex(RHS_INTERRUPT_RS422, RHSHalInterruptPriorityHighest, rhs_hal_rs422_irq_callback, serial);
#else
        rhs_hal_serial_rs422_unsupported();
#endif
        break;
    case RHSHalSerialIdMax:
    default:
        rhs_crash("No serial id");
    }
}

uint8_t rhs_hal_serial_async_rx(RHSHalSerial* serial)
{
    rhs_hal_serial_get_id(serial); /* asserts `serial` is a valid handle */
    rhs_assert(serial->enabled == true);
    rhs_assert(RHS_IS_IRQ_MODE());

    return LL_USART_ReceiveData8(serial->instance);
}

void rhs_hal_serial_async_rx_dma_configure(RHSHalSerial* serial, RHSHalSerialDmaRxCallback callback, void* context)
{
    RHSHalSerialId id = rhs_hal_serial_get_id(serial);
    rhs_assert(serial->enabled == true);
    rhs_assert(callback);
    serial->buffer_rx_ptr      = NULL;
    serial->buffer_rx_capacity = 0;
    serial->buffer_rx_written  = 0;
    serial->buffer_rx_read     = 0;
    serial->buffer_rx_last_pos = 0;

    serial->rx_byte_callback = NULL;
    serial->rx_dma_callback  = callback;
    serial->rx_context       = context;

    /* The USART's own IRQ stays registered (re-armed fresh below, not left over from a
     * prior async_rx_start()) alongside the DMA stream's -- both point at the same backend
     * callback, which already branches on buffer_rx_ptr. DMA's own TC/HT only fire once the
     * circular buffer fills to a half/full boundary; a burst much smaller than that (the
     * overwhelmingly common case) would otherwise never be noticed at all, since nothing
     * else would be listening for the USART's IDLE line to report "a short burst just
     * finished". Confirmed on hardware: without this, dma_rx() stayed empty forever for any
     * transfer under half the buffer size, even though the DMA had already written the
     * bytes into memory -- the data was there, nothing ever told software to look. */
    switch (id)
    {
    case RHSHalSerialIdRS232:
        rhs_hal_interrupt_set_isr(RHS_INTERRUPT_RS232, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHS_INTERRUPT_RS232, rhs_hal_rs232_irq_callback, serial);
        rhs_hal_interrupt_set_isr(RHS_DMA_RX_RS232, rhs_hal_rs232_irq_callback, serial);
        rhs_hal_rs232_async_rx_dma_configure();
        break;
    case RHSHalSerialIdRS485:
#if defined(BMPLC_M)
        rhs_crash("Not supported: UART5 has no DMA on this platform (RM0008)");
#else
        rhs_hal_interrupt_set_isr(RHS_INTERRUPT_RS485, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHS_INTERRUPT_RS485, rhs_hal_rs485_rx_irq_callback, serial);
        rhs_hal_interrupt_set_isr(RHS_DMA_RX_RS485, rhs_hal_rs485_rx_irq_callback, serial);
        rhs_hal_rs485_async_rx_dma_configure();
#endif
        break;
    case RHSHalSerialIdRS422:
#if defined(BMPLC_M)
        rhs_hal_interrupt_set_isr(RHS_INTERRUPT_RS422, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHS_INTERRUPT_RS422, rhs_hal_rs422_irq_callback, serial);
        rhs_hal_interrupt_set_isr(RHS_DMA_RX_RS422, rhs_hal_rs422_irq_callback, serial);
        rhs_hal_rs422_async_rx_dma_configure();
#else
        rhs_hal_serial_rs422_unsupported();
#endif
        break;
    case RHSHalSerialIdMax:
    default:
        rhs_crash("No serial id");
    }
}

void rhs_hal_serial_async_rx_dma_start(RHSHalSerial* serial, uint8_t* buffer, uint16_t buffer_size)
{
    RHSHalSerialId id        = rhs_hal_serial_get_id(serial);
    serial->buffer_rx_ptr    = buffer;
    serial->buffer_rx_capacity = buffer_size;
    switch (id)
    {
    case RHSHalSerialIdRS232:
        rhs_hal_rs232_async_rx_dma_start(buffer, buffer_size);
        break;
    case RHSHalSerialIdRS485:
#if defined(BMPLC_M)
        rhs_crash("Not supported: UART5 has no DMA on this platform (RM0008)");
#else
        rhs_hal_rs485_async_rx_dma_start(buffer, buffer_size);
#endif
        break;
    case RHSHalSerialIdRS422:
#if defined(BMPLC_M)
        rhs_hal_rs422_async_rx_dma_start(buffer, buffer_size);
#else
        rhs_hal_serial_rs422_unsupported();
#endif
        break;
    case RHSHalSerialIdMax:
    default:
        rhs_crash("No serial id");
    }
}

size_t rhs_hal_serial_dma_rx_bytes_available(RHSHalSerial* serial, size_t dma_remaining)
{
    rhs_assert(serial);
    rhs_assert(serial->buffer_rx_capacity > 0);
    size_t capacity = serial->buffer_rx_capacity;
    size_t pos      = (capacity - dma_remaining) % capacity;
    size_t last     = serial->buffer_rx_last_pos;
    size_t delta    = (pos >= last) ? (pos - last) : (capacity - last + pos);

    serial->buffer_rx_last_pos = pos;
    serial->buffer_rx_written += delta;
    return delta;
}

size_t rhs_hal_serial_dma_rx(RHSHalSerial* serial, uint8_t* data, size_t len)
{
    rhs_assert(serial);
    rhs_assert(data);
    if (serial->buffer_rx_capacity == 0)
        return 0;

    size_t available = serial->buffer_rx_written - serial->buffer_rx_read;
    size_t to_copy    = (len < available) ? len : available;

    size_t read = serial->buffer_rx_read % serial->buffer_rx_capacity;
    for (size_t i = 0; i < to_copy; i++)
    {
        data[i] = serial->buffer_rx_ptr[read];
        read     = (read + 1) % serial->buffer_rx_capacity;
    }
    serial->buffer_rx_read += to_copy;
    return to_copy;
}
