#include "rhs.h"
#include "hal_rs485.h"
#include "rhs_hal_serial.h"
#include "rhs_hal_serial_types_i.h"
#include "rhs_hal_gpio.h"

#define TAG "rs485"

#if defined(BMPLC_XL)

#    include "stm32f7xx_ll_rcc.h"
#    include "stm32f7xx_ll_dma.h"
#    include "stm32f7xx_ll_usart.h"
#    include "stm32f7xx_ll_bus.h"

static const RHSGpioPin rs485_de_pin = {.port = GPIOG, .pin = LL_GPIO_PIN_8};
static const RHSGpioPin rs485_tx_pin = {.port = GPIOC, .pin = LL_GPIO_PIN_6};
static const RHSGpioPin rs485_rx_pin = {.port = GPIOC, .pin = LL_GPIO_PIN_7};

void rhs_hal_rs485_init(void)
{
    /* USART6_DE is a dedicated AF pin here, not a plain GPIO -- HAL_RS485Ex_Init() (called by
     * rhs_hal_serial_init()) makes the peripheral assert/release it in hardware around every
     * transmission, so RHSHalSerial.de_pin stays {0} for this channel and
     * rhs_hal_serial_enable_direction()/disable_direction() are no-ops here by design. */
    __HAL_RCC_USART6_CLK_ENABLE();

    /**USART6 GPIO Configuration
    PG8     ------> USART6_DE
    PC6     ------> USART6_TX
    PC7     ------> USART6_RX
    */
    rhs_hal_gpio_init_ex(&rs485_de_pin,
                         RHSGpioModeAltFunctionPushPull,
                         RHSGpioPullNo,
                         RHSGpioSpeedVeryHigh,
                         RHSGpioAltFnUSART6);
    rhs_hal_gpio_init_ex(&rs485_tx_pin,
                         RHSGpioModeAltFunctionPushPull,
                         RHSGpioPullNo,
                         RHSGpioSpeedVeryHigh,
                         RHSGpioAltFnUSART6);
    rhs_hal_gpio_init_ex(&rs485_rx_pin,
                         RHSGpioModeAltFunctionPushPull,
                         RHSGpioPullNo,
                         RHSGpioSpeedVeryHigh,
                         RHSGpioAltFnUSART6);
}

void rhs_hal_rs485_rx_irq_callback(void* context)
{
    rhs_assert(context);
    RHSHalSerial*       serial = (RHSHalSerial*) context;
    RHSHalSerialRxEvent event  = 0;
    // Notification flags

    if (USART6->ISR & USART_ISR_RXNE)
    {
        event |= RHSHalSerialRxEventData;
    }
    if (USART6->ISR & USART_ISR_IDLE)
    {
        USART6->ICR = USART_ICR_IDLECF;
        event |= RHSHalSerialRxEventIdle;
    }
    // Error flags
    if (USART6->ISR & USART_ISR_ORE)
    {
        RHS_LOG_E(TAG, "RxOverrun");
        USART6->ICR = USART_ICR_ORECF;
        event |= RHSHalSerialRxEventOverrunError;
    }
    if (USART6->ISR & USART_ISR_NE)
    {
        RHS_LOG_E(TAG, "RxNoise");
        USART6->ICR = USART_ICR_NCF;
        event |= RHSHalSerialRxEventNoiseError;
    }
    if (USART6->ISR & USART_ISR_FE)
    {
        RHS_LOG_E(TAG, "RxFrameError");
        USART6->ICR = USART_ICR_FECF;
        event |= RHSHalSerialRxEventFrameError;
    }
    if (USART6->ISR & USART_ISR_PE)
    {
        RHS_LOG_E(TAG, "RxFrameErrorP");
        USART6->ICR = USART_ICR_PECF;
        event |= RHSHalSerialRxEventFrameError;
    }

    if (serial->buffer_rx_ptr == NULL)
    {
        if (serial->rx_byte_callback)
        {
            serial->rx_byte_callback(serial, event, serial->rx_context);
        }
    }
    else
    {
        if (!LL_DMA_IsActiveFlag_TE1(DMA2)) /* If no error in DMA call a callback*/
        {
            if (serial->rx_dma_callback)
            {
                size_t dma_remain = LL_DMA_GetDataLength(DMA2, LL_DMA_STREAM_1);
                size_t available  = rhs_hal_serial_dma_rx_bytes_available(serial, dma_remain);
                serial->rx_dma_callback(serial, event, (uint16_t) available, serial->rx_context);
            }
        }
        else
        {
            LL_DMA_ClearFlag_TE1(DMA2);
        }
        if (DMA2->LISR & DMA_LISR_HTIF1)
        {
            DMA2->LIFCR = DMA_LIFCR_CHTIF1;
        }
        if (DMA2->LISR & DMA_LISR_TCIF1)
        {
            DMA2->LIFCR = DMA_LIFCR_CTCIF1;
        }
    }
}

void rhs_hal_rs485_tx_irq_callback(void* context)
{
    rhs_assert(context);
    RHSHalSerial* serial = (RHSHalSerial*) context;
    if (serial->tx_byte_callback)
    {
        serial->tx_byte_callback(serial, serial->tx_context);
    }
    else
    {
        if (DMA2->HISR & DMA_HISR_TCIF6)
        {
            DMA2->HIFCR = DMA_HIFCR_CTCIF6;
        }
        if (serial->tx_dma_callback)
        {
            serial->tx_dma_callback(serial, serial->tx_context);
        }
    }
}

void rhs_hal_rs485_async_tx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    /* See hal_rs232.c's rhs_hal_rs232_async_tx_dma_start() for why this disable+wait comes
     * first -- confirmed on hardware that skipping it works for exactly one transfer per
     * configure() and silently never completes any transfer after that. */
    LL_DMA_DisableStream(DMA2, LL_DMA_STREAM_6);
    while (LL_DMA_IsEnabledStream(DMA2, LL_DMA_STREAM_6))
        ;
    LL_DMA_SetMemoryAddress(DMA2, LL_DMA_STREAM_6, (uint32_t) buffer);
    LL_DMA_SetDataLength(DMA2, LL_DMA_STREAM_6, buffer_size);
    LL_DMA_EnableStream(DMA2, LL_DMA_STREAM_6);
}

void rhs_hal_rs485_async_tx_dma_stop(void)
{
    /* NDTR/M0AR can only be written while the stream is disabled (RM0385) -- disable first
     * and wait for EN to actually clear (it only self-clears once any in-flight transfer
     * finishes) before touching them, instead of writing them while EN might still be 1. */
    LL_DMA_DisableStream(DMA2, LL_DMA_STREAM_6);
    while (LL_DMA_IsEnabledStream(DMA2, LL_DMA_STREAM_6))
        ;
    LL_DMA_SetMemoryAddress(DMA2, LL_DMA_STREAM_6, (uint32_t) NULL);
    LL_DMA_SetDataLength(DMA2, LL_DMA_STREAM_6, 0);

    LL_DMA_DisableIT_TC(DMA2, LL_DMA_STREAM_6);
    NVIC_DisableIRQ(DMA2_Stream6_IRQn);
}

void rhs_hal_rs485_async_tx_dma_configure(void)
{
    /* Init with LL driver */
    /* DMA controller clock enable */
    USART6->CR3 |= USART_CR3_DMAT;
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA2);

    DMA2_Stream6->CR &= ~(DMA_SxCR_EN);
    while ((DMA2_Stream6->CR & (DMA_SxCR_EN)))
        ;

    /* DMA interrupt init */
    /* DMA2_Stream6_IRQn interrupt configuration */
    LL_DMA_SetChannelSelection(DMA2, LL_DMA_STREAM_6, LL_DMA_CHANNEL_5);
    LL_DMA_SetDataTransferDirection(DMA2, LL_DMA_STREAM_6, LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
    LL_DMA_SetPeriphAddress(DMA2, LL_DMA_STREAM_6, (uint32_t) &USART6->TDR);
    LL_DMA_SetStreamPriorityLevel(DMA2, LL_DMA_STREAM_6, LL_DMA_PRIORITY_LOW);
    LL_DMA_SetMode(DMA2, LL_DMA_STREAM_6, LL_DMA_MODE_NORMAL);
    LL_DMA_SetPeriphIncMode(DMA2, LL_DMA_STREAM_6, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(DMA2, LL_DMA_STREAM_6, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(DMA2, LL_DMA_STREAM_6, LL_DMA_PDATAALIGN_BYTE);
    LL_DMA_SetMemorySize(DMA2, LL_DMA_STREAM_6, LL_DMA_MDATAALIGN_BYTE);
    LL_DMA_DisableFifoMode(DMA2, LL_DMA_STREAM_6);

    LL_DMA_EnableIT_TC(DMA2, LL_DMA_STREAM_6);
    NVIC_SetPriority(DMA2_Stream6_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 10, 0));
    NVIC_EnableIRQ(DMA2_Stream6_IRQn);
}

void rhs_hal_rs485_async_rx_dma_configure(void)
{
    /* IDLE is what lets a burst shorter than half the circular buffer get noticed promptly
     * -- see rhs_hal_serial_async_rx_dma_configure()'s comment for why DMA's own TC/HT
     * alone isn't enough. */
    LL_USART_EnableIT_IDLE(USART6);
    /* Init with LL driver */
    /* DMA controller clock enable */
    USART6->CR3 |= USART_CR3_DMAR;
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA2);

    DMA2_Stream1->CR &= ~(DMA_SxCR_EN);
    while ((DMA2_Stream1->CR & (DMA_SxCR_EN)))
        ;

    /* DMA interrupt init */
    /* DMA2_Stream1_IRQn interrupt configuration */
    LL_DMA_SetChannelSelection(DMA2, LL_DMA_STREAM_1, LL_DMA_CHANNEL_5);
    LL_DMA_SetDataTransferDirection(DMA2, LL_DMA_STREAM_1, LL_DMA_DIRECTION_PERIPH_TO_MEMORY);
    LL_DMA_SetPeriphAddress(DMA2, LL_DMA_STREAM_1, (uint32_t) &USART6->RDR);
    LL_DMA_SetStreamPriorityLevel(DMA2, LL_DMA_STREAM_1, LL_DMA_PRIORITY_LOW);
    /* Circular: a continuously-wrapping RX ring buffer -- see hal_rs232.c's identical
     * comment. Previously LL_DMA_MODE_NORMAL here, which stopped the whole DMA stream dead
     * after one buffer fill; combined with the read side never advancing past the first lap
     * (fixed by the pull-based rhs_hal_serial_dma_rx() now), RX DMA on this channel never
     * actually worked end to end before. */
    LL_DMA_SetMode(DMA2, LL_DMA_STREAM_1, LL_DMA_MODE_CIRCULAR);
    LL_DMA_SetPeriphIncMode(DMA2, LL_DMA_STREAM_1, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(DMA2, LL_DMA_STREAM_1, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(DMA2, LL_DMA_STREAM_1, LL_DMA_PDATAALIGN_BYTE);
    LL_DMA_SetMemorySize(DMA2, LL_DMA_STREAM_1, LL_DMA_MDATAALIGN_BYTE);

    if (LL_DMA_IsActiveFlag_HT1(DMA2))
        LL_DMA_ClearFlag_HT1(DMA2);
    if (LL_DMA_IsActiveFlag_TC1(DMA2))
        LL_DMA_ClearFlag_TC1(DMA2);
    if (LL_DMA_IsActiveFlag_TE1(DMA2))
        LL_DMA_ClearFlag_TE1(DMA2);

    LL_DMA_EnableIT_HT(DMA2, LL_DMA_STREAM_1);
    LL_DMA_EnableIT_TC(DMA2, LL_DMA_STREAM_1);
    NVIC_SetPriority(DMA2_Stream1_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 10, 0));
    NVIC_EnableIRQ(DMA2_Stream1_IRQn);
}

void rhs_hal_rs485_async_rx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    LL_DMA_SetMemoryAddress(DMA2, LL_DMA_STREAM_1, (uint32_t) buffer);
    LL_DMA_SetDataLength(DMA2, LL_DMA_STREAM_1, buffer_size);
    LL_DMA_EnableStream(DMA2, LL_DMA_STREAM_1);
}

void rhs_hal_rs485_async_rx_dma_stop(void)
{
    LL_DMA_DisableStream(DMA2, LL_DMA_STREAM_1);
    while (LL_DMA_IsEnabledStream(DMA2, LL_DMA_STREAM_1))
        ;
    LL_DMA_SetMemoryAddress(DMA2, LL_DMA_STREAM_1, (uint32_t) NULL);
    LL_DMA_SetDataLength(DMA2, LL_DMA_STREAM_1, 0);

    LL_DMA_DisableIT_TC(DMA2, LL_DMA_STREAM_1);
    NVIC_DisableIRQ(DMA2_Stream1_IRQn);
}

#elif defined(BMPLC_M)
#    include "stm32f1xx_ll_rcc.h"
#    include "stm32f1xx_ll_usart.h"

static const RHSGpioPin rs485_tx_pin = {.port = GPIOC, .pin = LL_GPIO_PIN_12};
static const RHSGpioPin rs485_rx_pin = {.port = GPIOD, .pin = LL_GPIO_PIN_2};
/* Must match the literal rhs_hal_serial_init() stores into RHSHalSerial.de_pin -- that's
 * what rhs_hal_serial_enable_direction()/disable_direction() actually drive; this file only
 * needs it to configure the pin itself as an output once, at init. */
static const RHSGpioPin rs485_de_pin = {.port = GPIOA, .pin = LL_GPIO_PIN_15};

void rhs_hal_rs485_init(void)
{
    __HAL_RCC_UART5_CLK_ENABLE();

    /**UART5 GPIO Configuration
    PC12     ------> UART5_TX
    PD02     ------> UART5_RX
    PA15     ------> UART5_DE (plain GPIO -- this family's UART5 has no hardware DE,
                      toggled manually via rhs_hal_serial_enable_direction()/disable_direction())
    */
    rhs_hal_gpio_init_ex(&rs485_tx_pin,
                         RHSGpioModeAltFunctionPushPull,
                         RHSGpioPullNo,
                         RHSGpioSpeedHigh,
                         RHSGpioAltFnUnused);
    rhs_hal_gpio_init(&rs485_rx_pin, RHSGpioModeInput, RHSGpioPullNo, RHSGpioSpeedHigh);
    rhs_hal_gpio_init(&rs485_de_pin, RHSGpioModeOutputPushPull, RHSGpioPullNo, RHSGpioSpeedHigh);
}

void rhs_hal_rs485_rx_irq_callback(void* context)
{
    rhs_assert(context);
    RHSHalSerial*       serial = (RHSHalSerial*) context;
    RHSHalSerialRxEvent event  = 0;
    // Notification flags

    if (UART5->SR & USART_SR_RXNE)
    {
        event |= RHSHalSerialRxEventData;
    }
    if (UART5->SR & USART_SR_IDLE)
    {
        (void) UART5->DR; /* read SR then DR -- the only F103 clear sequence for IDLE */
        event |= RHSHalSerialRxEventIdle;
    }
    // Error flags -- ORE/NE/FE/PE cleared the same way as hal_rs232.c's M branch; see its
    // comment for why no extra DR read belongs here.
    if (UART5->SR & USART_SR_ORE)
    {
        RHS_LOG_T(TAG, "RxOverrun", UART5->SR);
        event |= RHSHalSerialRxEventOverrunError;
    }
    if (UART5->SR & USART_SR_NE)
    {
        RHS_LOG_T(TAG, "RxNoise", UART5->SR);
        event |= RHSHalSerialRxEventNoiseError;
    }
    if (UART5->SR & USART_SR_FE)
    {
        RHS_LOG_T(TAG, "RxFrameError", UART5->SR);
        event |= RHSHalSerialRxEventFrameError;
    }
    if (UART5->SR & USART_SR_PE)
    {
        RHS_LOG_T(TAG, "RxFrameErrorP", UART5->SR);
        event |= RHSHalSerialRxEventFrameError;
    }

    if (serial->rx_byte_callback)
    {
        serial->rx_byte_callback(serial, event, serial->rx_context);
    }
}

/* UART5 does not generate DMA requests on STM32F103 at all (RM0008: DMA1/DMA2 request
 * mapping only covers USART1/2/3 and UART4) -- every DMA entry point below is permanently
 * unreachable on this platform, not a TODO. One shared helper instead of repeating the same
 * string literal in all 7 stubs. */
static void rhs_hal_rs485_dma_unsupported(void)
{
    rhs_crash("Not supported: UART5 has no DMA on this platform (RM0008)");
}

void rhs_hal_rs485_tx_irq_callback(void* context)
{
    rhs_hal_rs485_dma_unsupported();
}

void rhs_hal_rs485_async_tx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    rhs_hal_rs485_dma_unsupported();
}

void rhs_hal_rs485_async_tx_dma_stop(void)
{
    rhs_hal_rs485_dma_unsupported();
}

void rhs_hal_rs485_async_tx_dma_configure(void)
{
    rhs_hal_rs485_dma_unsupported();
}

void rhs_hal_rs485_async_rx_dma_configure(void)
{
    rhs_hal_rs485_dma_unsupported();
}

void rhs_hal_rs485_async_rx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    rhs_hal_rs485_dma_unsupported();
}

void rhs_hal_rs485_async_rx_dma_stop(void)
{
    rhs_hal_rs485_dma_unsupported();
}
#endif
