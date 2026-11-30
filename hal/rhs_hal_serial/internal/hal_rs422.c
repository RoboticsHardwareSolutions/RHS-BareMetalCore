#include "rhs.h"
#include "hal_rs422.h"
#include "rhs_hal_serial.h"
#include "rhs_hal_serial_types_i.h"

#define TAG "rs422"

#if defined(BMPLC_M)
#    include "rhs_hal_gpio.h"
#    include "stm32f1xx_ll_rcc.h"
#    include "stm32f1xx_ll_dma.h"
#    include "stm32f1xx_ll_usart.h"
#    include "stm32f1xx_ll_bus.h"

/* UART4 TX/RX fixed on PC10/PC11 on STM32F103 -- no AFIO remap option for this peripheral. */
static const RHSGpioPin rs422_tx_pin = {.port = GPIOC, .pin = LL_GPIO_PIN_10};
static const RHSGpioPin rs422_rx_pin = {.port = GPIOC, .pin = LL_GPIO_PIN_11};

void rhs_hal_rs422_init(void)
{
    __HAL_RCC_UART4_CLK_ENABLE();

    rhs_hal_gpio_init_ex(&rs422_tx_pin,
                         RHSGpioModeAltFunctionPushPull,
                         RHSGpioPullNo,
                         RHSGpioSpeedHigh,
                         RHSGpioAltFnUnused);
    rhs_hal_gpio_init(&rs422_rx_pin, RHSGpioModeInput, RHSGpioPullNo, RHSGpioSpeedHigh);
}

void rhs_hal_rs422_irq_callback(void* context)
{
    rhs_assert(context);
    RHSHalSerial*       serial = (RHSHalSerial*) context;
    RHSHalSerialRxEvent event  = 0;
    // Notification flags

    if (UART4->SR & USART_SR_RXNE)
    {
        event |= RHSHalSerialRxEventData;
    }
    if (UART4->SR & USART_SR_IDLE)
    {
        (void) UART4->DR; /* read SR then DR -- the only F103 clear sequence for IDLE */
        event |= RHSHalSerialRxEventIdle;
    }
    // Error flags -- ORE/NE/FE/PE cleared the same way as hal_rs232.c's M branch; see its
    // comment for why no extra DR read belongs here.
    if (UART4->SR & USART_SR_ORE)
    {
        RHS_LOG_T(TAG, "RxOverrun", UART4->SR);
        event |= RHSHalSerialRxEventOverrunError;
    }
    if (UART4->SR & USART_SR_NE)
    {
        RHS_LOG_T(TAG, "RxNoise", UART4->SR);
        event |= RHSHalSerialRxEventNoiseError;
    }
    if (UART4->SR & USART_SR_FE)
    {
        RHS_LOG_T(TAG, "RxFrameError", UART4->SR);
        event |= RHSHalSerialRxEventFrameError;
    }
    if (UART4->SR & USART_SR_PE)
    {
        RHS_LOG_T(TAG, "RxFrameErrorP", UART4->SR);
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
        /* Runs for the DMA channel's own IRQ in DMA mode -- see hal_rs232.c's XL branch for
         * the full reasoning; must clear TC/HT here or the interrupt never progresses. */
        if (LL_DMA_IsActiveFlag_HT3(DMA2))
            LL_DMA_ClearFlag_HT3(DMA2);
        if (LL_DMA_IsActiveFlag_TC3(DMA2))
            LL_DMA_ClearFlag_TC3(DMA2);
        if (serial->rx_dma_callback)
        {
            size_t dma_remain = LL_DMA_GetDataLength(DMA2, LL_DMA_CHANNEL_3);
            size_t available  = rhs_hal_serial_dma_rx_bytes_available(serial, dma_remain);
            serial->rx_dma_callback(serial, event, (uint16_t) available, serial->rx_context);
        }
    }
}

void rhs_hal_rs422_tx_irq_callback(void* context)
{
    rhs_assert(context);
    RHSHalSerial* serial = (RHSHalSerial*) context;
    if (serial->tx_byte_callback)
    {
        serial->tx_byte_callback(serial, serial->tx_context);
    }
    else
    {
        LL_DMA_ClearFlag_TC5(DMA2);
        if (serial->tx_dma_callback)
        {
            serial->tx_dma_callback(serial, serial->tx_context);
        }
    }
}

void rhs_hal_rs422_async_tx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    /* See hal_rs232.c's rhs_hal_rs232_async_tx_dma_start() for why this disable+wait comes
     * first -- confirmed on hardware that skipping it works for exactly one transfer per
     * configure() and silently never completes any transfer after that. */
    LL_DMA_DisableChannel(DMA2, LL_DMA_CHANNEL_5);
    while (LL_DMA_IsEnabledChannel(DMA2, LL_DMA_CHANNEL_5))
        ;
    LL_DMA_SetMemoryAddress(DMA2, LL_DMA_CHANNEL_5, (uint32_t) buffer);
    LL_DMA_SetDataLength(DMA2, LL_DMA_CHANNEL_5, buffer_size);
    LL_DMA_EnableChannel(DMA2, LL_DMA_CHANNEL_5);
}

void rhs_hal_rs422_async_tx_dma_stop(void)
{
    LL_DMA_DisableChannel(DMA2, LL_DMA_CHANNEL_5);
    LL_DMA_SetMemoryAddress(DMA2, LL_DMA_CHANNEL_5, (uint32_t) NULL);
    LL_DMA_SetDataLength(DMA2, LL_DMA_CHANNEL_5, 0);

    LL_DMA_DisableIT_TC(DMA2, LL_DMA_CHANNEL_5);
    NVIC_DisableIRQ(DMA2_Channel4_5_IRQn);
}

void rhs_hal_rs422_async_tx_dma_configure(void)
{
    UART4->CR3 |= USART_CR3_DMAT;
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA2);

    LL_DMA_DisableChannel(DMA2, LL_DMA_CHANNEL_5);

    /* No LL_DMA_SetChannelSelection on F1: fixed hardware request mapping (RM0008) --
     * DMA2 Channel5 = UART4_TX, DMA2 Channel3 = UART4_RX. UART5 isn't in either DMA1/DMA2
     * request table at all, which is why RS485/M stays IRQ-only. */
    LL_DMA_SetDataTransferDirection(DMA2, LL_DMA_CHANNEL_5, LL_DMA_DIRECTION_MEMORY_TO_PERIPH);
    LL_DMA_SetPeriphAddress(DMA2, LL_DMA_CHANNEL_5, (uint32_t) &UART4->DR);
    LL_DMA_SetChannelPriorityLevel(DMA2, LL_DMA_CHANNEL_5, LL_DMA_PRIORITY_LOW);
    LL_DMA_SetMode(DMA2, LL_DMA_CHANNEL_5, LL_DMA_MODE_NORMAL);
    LL_DMA_SetPeriphIncMode(DMA2, LL_DMA_CHANNEL_5, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(DMA2, LL_DMA_CHANNEL_5, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(DMA2, LL_DMA_CHANNEL_5, LL_DMA_PDATAALIGN_BYTE);
    LL_DMA_SetMemorySize(DMA2, LL_DMA_CHANNEL_5, LL_DMA_MDATAALIGN_BYTE);

    LL_DMA_EnableIT_TC(DMA2, LL_DMA_CHANNEL_5);
    /* DMA2 Channel4 and Channel5 share one NVIC line on STM32F103 (RM0008) -- there is no
     * separate DMA2_Channel5_IRQn. Nothing in this project uses Channel4, so dispatching the
     * shared vector unconditionally to the Channel5 (RHSHalInterruptIdDMA2Channel5) callback
     * is correct as-is; see rhs_hal_interrupt.c's DMA2_Channel4_5_IRQHandler(). */
    NVIC_SetPriority(DMA2_Channel4_5_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 10, 0));
    NVIC_EnableIRQ(DMA2_Channel4_5_IRQn);
}

void rhs_hal_rs422_async_rx_dma_configure(void)
{
    /* IDLE is what lets a burst shorter than half the circular buffer get noticed promptly
     * -- see rhs_hal_serial_async_rx_dma_configure()'s comment for why DMA's own TC/HT
     * alone isn't enough. */
    LL_USART_EnableIT_IDLE(UART4);
    UART4->CR3 |= USART_CR3_DMAR;
    LL_AHB1_GRP1_EnableClock(LL_AHB1_GRP1_PERIPH_DMA2);

    LL_DMA_DisableChannel(DMA2, LL_DMA_CHANNEL_3);

    LL_DMA_SetDataTransferDirection(DMA2, LL_DMA_CHANNEL_3, LL_DMA_DIRECTION_PERIPH_TO_MEMORY);
    LL_DMA_SetPeriphAddress(DMA2, LL_DMA_CHANNEL_3, (uint32_t) &UART4->DR);
    LL_DMA_SetChannelPriorityLevel(DMA2, LL_DMA_CHANNEL_3, LL_DMA_PRIORITY_LOW);
    LL_DMA_SetMode(DMA2, LL_DMA_CHANNEL_3, LL_DMA_MODE_CIRCULAR);
    LL_DMA_SetPeriphIncMode(DMA2, LL_DMA_CHANNEL_3, LL_DMA_PERIPH_NOINCREMENT);
    LL_DMA_SetMemoryIncMode(DMA2, LL_DMA_CHANNEL_3, LL_DMA_MEMORY_INCREMENT);
    LL_DMA_SetPeriphSize(DMA2, LL_DMA_CHANNEL_3, LL_DMA_PDATAALIGN_BYTE);
    LL_DMA_SetMemorySize(DMA2, LL_DMA_CHANNEL_3, LL_DMA_MDATAALIGN_BYTE);

    LL_DMA_ClearFlag_HT3(DMA2);
    LL_DMA_ClearFlag_TC3(DMA2);

    LL_DMA_EnableIT_HT(DMA2, LL_DMA_CHANNEL_3);
    LL_DMA_EnableIT_TC(DMA2, LL_DMA_CHANNEL_3);
    NVIC_SetPriority(DMA2_Channel3_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 10, 0));
    NVIC_EnableIRQ(DMA2_Channel3_IRQn);
}

void rhs_hal_rs422_async_rx_dma_start(const uint8_t* buffer, uint16_t buffer_size)
{
    LL_DMA_SetMemoryAddress(DMA2, LL_DMA_CHANNEL_3, (uint32_t) buffer);
    LL_DMA_SetDataLength(DMA2, LL_DMA_CHANNEL_3, buffer_size);
    LL_DMA_EnableChannel(DMA2, LL_DMA_CHANNEL_3);
}

void rhs_hal_rs422_async_rx_dma_stop(void)
{
    LL_DMA_DisableChannel(DMA2, LL_DMA_CHANNEL_3);
    LL_DMA_SetMemoryAddress(DMA2, LL_DMA_CHANNEL_3, (uint32_t) NULL);
    LL_DMA_SetDataLength(DMA2, LL_DMA_CHANNEL_3, 0);

    NVIC_DisableIRQ(DMA2_Channel3_IRQn);
}

#endif
