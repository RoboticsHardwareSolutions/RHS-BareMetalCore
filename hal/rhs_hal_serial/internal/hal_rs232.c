#include "rhs.h"
#include "hal_rs232.h"
#include "rhs_hal_serial.h"
#include "rhs_hal_serial_types_i.h"
#include "rhs_hal_gpio.h"

#define TAG "rs232"

#if defined(BMPLC_XL)

#    include "stm32f7xx_ll_rcc.h"
#    include "stm32f7xx_ll_dma.h"
#    include "stm32f7xx_ll_usart.h"
#    include "stm32f7xx_ll_bus.h"

static const RHSGpioPin rs232_tx_pin = {.port = GPIOD, .pin = LL_GPIO_PIN_8};
static const RHSGpioPin rs232_rx_pin = {.port = GPIOD, .pin = LL_GPIO_PIN_9};

void rhs_hal_rs232_init(void)
{
    RCC_PeriphCLKInitTypeDef PeriphClkInitStruct = {0};
    PeriphClkInitStruct.PeriphClockSelection      = RCC_PERIPHCLK_USART3;
    PeriphClkInitStruct.Usart3ClockSelection       = RCC_USART3CLKSOURCE_PCLK1;
    rhs_assert(HAL_RCCEx_PeriphCLKConfig(&PeriphClkInitStruct) == HAL_OK);
    __HAL_RCC_USART3_CLK_ENABLE();

    /**USART3 GPIO Configuration
    PD8     ------> USART3_TX
    PD9     ------> USART3_RX
    */
    rhs_hal_gpio_init_ex(&rs232_tx_pin,
                         RHSGpioModeAltFunctionPushPull,
                         RHSGpioPullNo,
                         RHSGpioSpeedVeryHigh,
                         RHSGpioAltFnUSART3);
    rhs_hal_gpio_init_ex(&rs232_rx_pin,
                         RHSGpioModeAltFunctionPushPull,
                         RHSGpioPullNo,
                         RHSGpioSpeedVeryHigh,
                         RHSGpioAltFnUSART3);
}

void rhs_hal_rs232_irq_callback(void* context)
{
    rhs_assert(context);
    RHSHalSerial*       serial = (RHSHalSerial*) context;
    RHSHalSerialRxEvent event  = 0;
    // Notification flags

    if (USART3->ISR & USART_ISR_RXNE)
    {
        event |= RHSHalSerialRxEventData;
    }
    if (USART3->ISR & USART_ISR_IDLE)
    {
        USART3->ICR = USART_ICR_IDLECF;
        event |= RHSHalSerialRxEventIdle;
    }
    // Error flags
    if (USART3->ISR & USART_ISR_ORE)
    {
        RHS_LOG_E(TAG, "RxOverrun", USART3->ISR);
        USART3->ICR = USART_ICR_ORECF;
        event |= RHSHalSerialRxEventOverrunError;
    }
    if (USART3->ISR & USART_ISR_NE)
    {
        RHS_LOG_E(TAG, "RxNoise", USART3->ISR);
        USART3->ICR = USART_ICR_NCF;
        event |= RHSHalSerialRxEventNoiseError;
    }
    if (USART3->ISR & USART_ISR_FE)
    {
        RHS_LOG_E(TAG, "RxFrameError", USART3->ISR);
        USART3->ICR = USART_ICR_FECF;
        event |= RHSHalSerialRxEventFrameError;
    }
    if (USART3->ISR & USART_ISR_PE)
    {
        RHS_LOG_E(TAG, "RxFrameErrorP", USART3->ISR);
        USART3->ICR = USART_ICR_PECF;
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
        /* This handler runs for both the USART IRQ (byte mode) and, in DMA mode, the DMA
         * stream's own IRQ (registered in place of the USART one -- see
         * rhs_hal_serial_async_rx_dma_configure()). TC/HT are level-held until explicitly
         * cleared; skipping this, as the first cut of this file did, either means the
         * interrupt never fires at all (if EnableIT_TC/HT was also missing, which it was)
         * or -- once that's fixed -- an immediate re-entry storm. */
        if (LL_DMA_IsActiveFlag_HT1(DMA1))
            LL_DMA_ClearFlag_HT1(DMA1);
        if (LL_DMA_IsActiveFlag_TC1(DMA1))
            LL_DMA_ClearFlag_TC1(DMA1);
        if (serial->rx_dma_callback)
        {
            size_t dma_remain = LL_DMA_GetDataLength(DMA1, LL_DMA_STREAM_1);
            size_t available  = rhs_hal_serial_dma_rx_bytes_available(serial, dma_remain);
            serial->rx_dma_callback(serial, event, (uint16_t) available, serial->rx_context);
        }
    }
}

void rhs_hal_rs232_tx_irq_callback(void* context)
{
    rhs_assert(context);
    RHSHalSerial* serial = (RHSHalSerial*) context;
    if (serial->tx_byte_callback)
    {
        serial->tx_byte_callback(serial, serial->tx_context);
    }
    else
    {
        if (DMA1->LISR & DMA_LISR_TCIF3)
        {
            DMA1->LIFCR = DMA_LIFCR_CTCIF3;
        }
        if (serial->tx_dma_callback)
        {
            serial->tx_dma_callback(serial, serial->tx_context);
        }
    }
}

void rhs_hal_rs232_async_tx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    /* NDTR/M0AR are only guaranteed writable while the stream is disabled (RM0385) --
     * confirmed on hardware that skipping this, as the first cut of this function did, works
     * for exactly one transfer per configure() and then silently stops completing ANY further
     * one: NORMAL mode auto-clears EN on completion in principle, but nothing here forced the
     * stream to a known-disabled state before the *next* SetMemoryAddress/SetDataLength, so a
     * repeated start could land those writes while EN was still effectively live from the
     * previous transfer's teardown. Same fix as the stop functions' own comment, just applied
     * before re-arming instead of before tearing down. */
    LL_DMA_DisableStream(DMA1, LL_DMA_STREAM_3);
    while (LL_DMA_IsEnabledStream(DMA1, LL_DMA_STREAM_3))
        ;
    /* The stream does not restart while any of its flags is set (RM0410 8.3.18) */
    DMA1->LIFCR = DMA_LIFCR_CTCIF3 | DMA_LIFCR_CHTIF3 | DMA_LIFCR_CTEIF3 | DMA_LIFCR_CDMEIF3 | DMA_LIFCR_CFEIF3;
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_STREAM_3, (uint32_t) buffer);
    LL_DMA_SetDataLength(DMA1, LL_DMA_STREAM_3, buffer_size);
    LL_DMA_EnableStream(DMA1, LL_DMA_STREAM_3);
}

void rhs_hal_rs232_async_tx_dma_stop(void)
{
    LL_DMA_DisableStream(DMA1, LL_DMA_STREAM_3);
    while (LL_DMA_IsEnabledStream(DMA1, LL_DMA_STREAM_3))
        ;
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_STREAM_3, (uint32_t) NULL);
    LL_DMA_SetDataLength(DMA1, LL_DMA_STREAM_3, 0);

    LL_DMA_DisableIT_TC(DMA1, LL_DMA_STREAM_3);
    NVIC_DisableIRQ(DMA1_Stream3_IRQn);
}

void rhs_hal_rs232_async_tx_dma_configure(void)
{
    /* Init with LL driver */
    /* DMA controller clock enable */
    USART3->CR3 |= USART_CR3_DMAT;
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);

    DMA1_Stream3->CR &= ~(DMA_SxCR_EN);
    while ((DMA1_Stream3->CR & (DMA_SxCR_EN)))
        ;

    /* DMA interrupt init */
    /* DMA1_Stream3_IRQn interrupt configuration */
    LL_DMA_SetChannelSelection(DMA1, LL_DMA_STREAM_3, LL_DMA_CHANNEL_4);
    LL_DMA_SetDataTransferDirection(DMA1, LL_DMA_STREAM_3, LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
    LL_DMA_SetPeriphAddress(DMA1, LL_DMA_STREAM_3, (uint32_t) &USART3->TDR);
    LL_DMA_SetStreamPriorityLevel(DMA1, LL_DMA_STREAM_3, LL_DMA_PRIORITY_LOW);
    LL_DMA_SetMode(DMA1, LL_DMA_STREAM_3, LL_DMA_MODE_NORMAL);
    LL_DMA_SetPeriphIncMode(DMA1, LL_DMA_STREAM_3, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(DMA1, LL_DMA_STREAM_3, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(DMA1, LL_DMA_STREAM_3, LL_DMA_PDATAALIGN_BYTE);
    LL_DMA_SetMemorySize(DMA1, LL_DMA_STREAM_3, LL_DMA_MDATAALIGN_BYTE);
    LL_DMA_DisableFifoMode(DMA1, LL_DMA_STREAM_3);

    LL_DMA_EnableIT_TC(DMA1, LL_DMA_STREAM_3);
    NVIC_SetPriority(DMA1_Stream3_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 10, 0));
    NVIC_EnableIRQ(DMA1_Stream3_IRQn);
}

void rhs_hal_rs232_async_rx_dma_configure(void)
{
    /* IDLE is what lets a burst shorter than half the circular buffer get noticed promptly
     * -- see rhs_hal_serial_async_rx_dma_configure()'s comment for why DMA's own TC/HT
     * alone isn't enough. */
    LL_USART_EnableIT_IDLE(USART3);
    USART3->CR3 |= USART_CR3_DMAR;
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);

    DMA1_Stream1->CR &= ~(DMA_SxCR_EN);
    while ((DMA1_Stream1->CR & (DMA_SxCR_EN)))
        ;

    LL_DMA_SetChannelSelection(DMA1, LL_DMA_STREAM_1, LL_DMA_CHANNEL_4);
    LL_DMA_SetDataTransferDirection(DMA1, LL_DMA_STREAM_1, LL_DMA_DIRECTION_PERIPH_TO_MEMORY);
    LL_DMA_SetPeriphAddress(DMA1, LL_DMA_STREAM_1, (uint32_t) &USART3->RDR);
    LL_DMA_SetStreamPriorityLevel(DMA1, LL_DMA_STREAM_1, LL_DMA_PRIORITY_LOW);
    /* Circular: a continuously-wrapping RX ring buffer, not a one-shot capture -- the whole
     * point of the pull-style rhs_hal_serial_dma_rx() API is that the DMA keeps running
     * without CPU intervention between reads. */
    LL_DMA_SetMode(DMA1, LL_DMA_STREAM_1, LL_DMA_MODE_CIRCULAR);
    LL_DMA_SetPeriphIncMode(DMA1, LL_DMA_STREAM_1, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(DMA1, LL_DMA_STREAM_1, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(DMA1, LL_DMA_STREAM_1, LL_DMA_PDATAALIGN_BYTE);
    LL_DMA_SetMemorySize(DMA1, LL_DMA_STREAM_1, LL_DMA_MDATAALIGN_BYTE);
    LL_DMA_DisableFifoMode(DMA1, LL_DMA_STREAM_1);

    if (LL_DMA_IsActiveFlag_HT1(DMA1))
        LL_DMA_ClearFlag_HT1(DMA1);
    if (LL_DMA_IsActiveFlag_TC1(DMA1))
        LL_DMA_ClearFlag_TC1(DMA1);
    if (LL_DMA_IsActiveFlag_TE1(DMA1))
        LL_DMA_ClearFlag_TE1(DMA1);

    /* Both TC (buffer wrap) and HT (halfway) -- circular mode's NDTR only tells
     * rhs_hal_serial_dma_rx_bytes_available() the live position when something actually
     * calls it; without an interrupt at all (TC alone fires once per full buffer), the
     * consumer-visible write position would lag live DMA progress by up to one whole
     * buffer. */
    LL_DMA_EnableIT_HT(DMA1, LL_DMA_STREAM_1);
    LL_DMA_EnableIT_TC(DMA1, LL_DMA_STREAM_1);
    NVIC_SetPriority(DMA1_Stream1_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 10, 0));
    NVIC_EnableIRQ(DMA1_Stream1_IRQn);
}

void rhs_hal_rs232_async_rx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_STREAM_1, (uint32_t) buffer);
    LL_DMA_SetDataLength(DMA1, LL_DMA_STREAM_1, buffer_size);
    LL_DMA_EnableStream(DMA1, LL_DMA_STREAM_1);
}

void rhs_hal_rs232_async_rx_dma_stop(void)
{
    LL_DMA_DisableStream(DMA1, LL_DMA_STREAM_1);
    while (LL_DMA_IsEnabledStream(DMA1, LL_DMA_STREAM_1))
        ;
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_STREAM_1, (uint32_t) NULL);
    LL_DMA_SetDataLength(DMA1, LL_DMA_STREAM_1, 0);

    NVIC_DisableIRQ(DMA1_Stream1_IRQn);
}

#elif defined(BMPLC_M)
#    include "stm32f1xx_ll_rcc.h"
#    include "stm32f1xx_ll_dma.h"
#    include "stm32f1xx_ll_usart.h"
#    include "stm32f1xx_ll_bus.h"

static const RHSGpioPin rs232_tx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_10};
static const RHSGpioPin rs232_rx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_11};

void rhs_hal_rs232_init(void)
{
    __HAL_RCC_USART3_CLK_ENABLE();

    /**USART3 GPIO Configuration
    PB10     ------> USART3_TX
    PB11     ------> USART3_RX
    */
    rhs_hal_gpio_init_ex(&rs232_tx_pin,
                         RHSGpioModeAltFunctionPushPull,
                         RHSGpioPullNo,
                         RHSGpioSpeedHigh,
                         RHSGpioAltFnUnused);
    rhs_hal_gpio_init(&rs232_rx_pin, RHSGpioModeInput, RHSGpioPullNo, RHSGpioSpeedHigh);
}

void rhs_hal_rs232_irq_callback(void* context)
{
    rhs_assert(context);
    RHSHalSerial*       serial = (RHSHalSerial*) context;
    RHSHalSerialRxEvent event  = 0;
    // Notification flags

    if (USART3->SR & USART_SR_RXNE)
    {
        event |= RHSHalSerialRxEventData;
    }
    if (USART3->SR & USART_SR_IDLE)
    {
        (void) USART3->DR; /* read SR then DR -- the only F103 clear sequence for IDLE */
        event |= RHSHalSerialRxEventIdle;
    }
    // Error flags -- ORE/NE/FE/PE are cleared by the same SR-then-DR sequence, completed by
    // the consumer's rhs_hal_serial_async_rx() call in response to RHSHalSerialRxEventData
    // (ORE/NE/FE/PE cannot be set without RXNE also being set on this family).
    if (USART3->SR & USART_SR_ORE)
    {
        RHS_LOG_T(TAG, "RxOverrun", USART3->SR);
        event |= RHSHalSerialRxEventOverrunError;
    }
    if (USART3->SR & USART_SR_NE)
    {
        RHS_LOG_T(TAG, "RxNoise", USART3->SR);
        event |= RHSHalSerialRxEventNoiseError;
    }
    if (USART3->SR & USART_SR_FE)
    {
        RHS_LOG_T(TAG, "RxFrameError", USART3->SR);
        event |= RHSHalSerialRxEventFrameError;
    }
    if (USART3->SR & USART_SR_PE)
    {
        RHS_LOG_T(TAG, "RxFrameErrorP", USART3->SR);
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
        /* Runs for the DMA channel's own IRQ in DMA mode (see hal_rs232.c's XL branch for
         * the full reasoning) -- must clear TC/HT here or the interrupt never progresses. */
        if (LL_DMA_IsActiveFlag_HT3(DMA1))
            LL_DMA_ClearFlag_HT3(DMA1);
        if (LL_DMA_IsActiveFlag_TC3(DMA1))
            LL_DMA_ClearFlag_TC3(DMA1);
        size_t dma_remain = LL_DMA_GetDataLength(DMA1, LL_DMA_CHANNEL_3);
        if (serial->rx_dma_callback)
        {
            size_t available = rhs_hal_serial_dma_rx_bytes_available(serial, dma_remain);
            serial->rx_dma_callback(serial, event, (uint16_t) available, serial->rx_context);
        }
    }
}

void rhs_hal_rs232_tx_irq_callback(void* context)
{
    rhs_assert(context);
    RHSHalSerial* serial = (RHSHalSerial*) context;
    if (serial->tx_byte_callback)
    {
        serial->tx_byte_callback(serial, serial->tx_context);
    }
    else
    {
        LL_DMA_ClearFlag_TC2(DMA1);
        if (serial->tx_dma_callback)
        {
            serial->tx_dma_callback(serial, serial->tx_context);
        }
    }
}

void rhs_hal_rs232_async_tx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    /* See hal_rs232.c's XL rhs_hal_rs232_async_tx_dma_start() for why this disable+wait comes
     * first -- confirmed on hardware that skipping it works for exactly one transfer per
     * configure() and silently never completes any transfer after that. */
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);
    while (LL_DMA_IsEnabledChannel(DMA1, LL_DMA_CHANNEL_2))
        ;
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_2, (uint32_t) buffer);
    LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_2, buffer_size);
    LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_2);
}

void rhs_hal_rs232_async_tx_dma_stop(void)
{
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_2, (uint32_t) NULL);
    LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_2, 0);

    LL_DMA_DisableIT_TC(DMA1, LL_DMA_CHANNEL_2);
    NVIC_DisableIRQ(DMA1_Channel2_IRQn);
}

void rhs_hal_rs232_async_tx_dma_configure(void)
{
    USART3->CR3 |= USART_CR3_DMAT;
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);

    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_2);

    /* No LL_DMA_SetChannelSelection on F1: the channel number itself is the fixed hardware
     * request source (RM0008) -- Channel2 = USART3_TX, Channel3 = USART3_RX. */
    LL_DMA_SetDataTransferDirection(DMA1, LL_DMA_CHANNEL_2, LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
    LL_DMA_SetPeriphAddress(DMA1, LL_DMA_CHANNEL_2, (uint32_t) &USART3->DR);
    LL_DMA_SetChannelPriorityLevel(DMA1, LL_DMA_CHANNEL_2, LL_DMA_PRIORITY_LOW);
    LL_DMA_SetMode(DMA1, LL_DMA_CHANNEL_2, LL_DMA_MODE_NORMAL);
    LL_DMA_SetPeriphIncMode(DMA1, LL_DMA_CHANNEL_2, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(DMA1, LL_DMA_CHANNEL_2, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(DMA1, LL_DMA_CHANNEL_2, LL_DMA_PDATAALIGN_BYTE);
    LL_DMA_SetMemorySize(DMA1, LL_DMA_CHANNEL_2, LL_DMA_MDATAALIGN_BYTE);

    LL_DMA_EnableIT_TC(DMA1, LL_DMA_CHANNEL_2);
    NVIC_SetPriority(DMA1_Channel2_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 10, 0));
    NVIC_EnableIRQ(DMA1_Channel2_IRQn);
}

void rhs_hal_rs232_async_rx_dma_configure(void)
{
    /* IDLE is what lets a burst shorter than half the circular buffer get noticed promptly
     * -- see rhs_hal_serial_async_rx_dma_configure()'s comment for why DMA's own TC/HT
     * alone isn't enough. */
    LL_USART_EnableIT_IDLE(USART3);
    USART3->CR3 |= USART_CR3_DMAR;
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA1);

    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_3);

    LL_DMA_SetDataTransferDirection(DMA1, LL_DMA_CHANNEL_3, LL_DMA_DIRECTION_PERIPH_TO_MEMORY);
    LL_DMA_SetPeriphAddress(DMA1, LL_DMA_CHANNEL_3, (uint32_t) &USART3->DR);
    LL_DMA_SetChannelPriorityLevel(DMA1, LL_DMA_CHANNEL_3, LL_DMA_PRIORITY_LOW);
    LL_DMA_SetMode(DMA1, LL_DMA_CHANNEL_3, LL_DMA_MODE_CIRCULAR);
    LL_DMA_SetPeriphIncMode(DMA1, LL_DMA_CHANNEL_3, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(DMA1, LL_DMA_CHANNEL_3, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(DMA1, LL_DMA_CHANNEL_3, LL_DMA_PDATAALIGN_BYTE);
    LL_DMA_SetMemorySize(DMA1, LL_DMA_CHANNEL_3, LL_DMA_MDATAALIGN_BYTE);

    LL_DMA_ClearFlag_HT3(DMA1);
    LL_DMA_ClearFlag_TC3(DMA1);

    LL_DMA_EnableIT_HT(DMA1, LL_DMA_CHANNEL_3);
    LL_DMA_EnableIT_TC(DMA1, LL_DMA_CHANNEL_3);
    NVIC_SetPriority(DMA1_Channel3_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 10, 0));
    NVIC_EnableIRQ(DMA1_Channel3_IRQn);
}

void rhs_hal_rs232_async_rx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_3, (uint32_t) buffer);
    LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_3, buffer_size);
    LL_DMA_EnableChannel(DMA1, LL_DMA_CHANNEL_3);
}

void rhs_hal_rs232_async_rx_dma_stop(void)
{
    LL_DMA_DisableChannel(DMA1, LL_DMA_CHANNEL_3);
    LL_DMA_SetMemoryAddress(DMA1, LL_DMA_CHANNEL_3, (uint32_t) NULL);
    LL_DMA_SetDataLength(DMA1, LL_DMA_CHANNEL_3, 0);

    NVIC_DisableIRQ(DMA1_Channel3_IRQn);
}

#endif
