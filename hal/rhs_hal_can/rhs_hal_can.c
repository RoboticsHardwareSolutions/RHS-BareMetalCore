/* rhs_hal_can for the bxCAN peripheral (STM32F1/F4/F7), FDCAN is in rhs_hal_can_fdcan.c */
#include "rcan.h"

#if defined(RCAN_BACKEND_BXCAN)

#include "stdbool.h"
#include "rhs.h"
#include "rhs_hal_can.h"
#include "rhs_hal_gpio.h"
#include "rhs_hal.h"

#define TAG "rhs_hal_can"

#define CAN_LOG_E(...) RHS_LOG_E(TAG, __VA_ARGS__)
#ifndef CAN_LOG_E
#    define CAN_LOG_E(...)
#endif

typedef struct
{
    bool                      enabled;
    rcan                      rcan;
    uint8_t                   lec;
    uint8_t                   tec;
    uint8_t                   rec;
    RHSHalCANAsyncRxCallback  rx_callback;
    void*                     rx_context;
    RHSHalCANAsyncTxCallback  tx_callback;
    void*                     tx_context;
    RHSHalCANAsyncSCECallback sce_callback;
    void*                     sce_context;
    RHSHalCANStatistic        statistic;
} RHSHalCAN;

static RHSHalCAN rhs_hal_can[RHSHalCANIdMax] = {0};

static uint32_t HAL_RCC_CAN1_CLK_ENABLED = 0;

#if defined(BMPLC_XL)
/* BMPLC_XL: CAN1 pins are selected at runtime by strap pin PG10:
   PG10 == low  -> PA11 (RX) / PA12 (TX)
   PG10 == high -> PD0  (RX) / PD1  (TX)
   The selection is remembered here so MspDeInit deinits the right pins. */
static const RHSGpioPin can1_strap_pin = {.port = GPIOG, .pin = LL_GPIO_PIN_10};
static const RHSGpioPin can1_pd0_pin   = {.port = GPIOD, .pin = LL_GPIO_PIN_0};
static const RHSGpioPin can1_pd1_pin   = {.port = GPIOD, .pin = LL_GPIO_PIN_1};
static const RHSGpioPin can1_pa11_pin  = {.port = GPIOA, .pin = LL_GPIO_PIN_11};
static const RHSGpioPin can1_pa12_pin  = {.port = GPIOA, .pin = LL_GPIO_PIN_12};
static const RHSGpioPin* rhs_hal_can1_rx_pin = &can1_pa11_pin;
static const RHSGpioPin* rhs_hal_can1_tx_pin = &can1_pa12_pin;
#elif defined(BMPLC_M)
/* BMPLC_M: CAN1 fixed on PB8 (RX) / PB9 (TX), AFIO remap CAN1_2 -- F103 has no per-pin AF
   number to set (unlike F4/F7/G0), the remap register alone selects the peripheral. */
static const RHSGpioPin can1_m_rx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_8};
static const RHSGpioPin can1_m_tx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_9};
#elif defined(STM32F407xx) || defined(STM32F405xx)
static const RHSGpioPin can1_f4_rx_pin = {.port = GPIOD, .pin = LL_GPIO_PIN_0};
static const RHSGpioPin can1_f4_tx_pin = {.port = GPIOD, .pin = LL_GPIO_PIN_1};
static const RHSGpioPin can2_f4_rx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_5};
static const RHSGpioPin can2_f4_tx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_6};
#endif

void HAL_CAN_MspInit(CAN_HandleTypeDef* canHandle)
{
#if defined(BMPLC_XL)
    if (canHandle->Instance == CAN1)
    {
        __HAL_RCC_CAN1_CLK_ENABLE();

        /* Check strap pin PG10 BEFORE configuring CAN1 pins:
           low  -> PA11/PA12, high -> PD0/PD1 */
        rhs_hal_gpio_init(&can1_strap_pin, RHSGpioModeInput, RHSGpioPullDown, RHSGpioSpeedHigh);
        if (rhs_hal_gpio_read(&can1_strap_pin))
        {
            /* PG10 pulled to power -> CAN1 on PD0/PD1 */
            rhs_hal_gpio_init_ex(&can1_pd0_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
            rhs_hal_gpio_init_ex(&can1_pd1_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
            LL_GPIO_SetAFPin_0_7(GPIOD, LL_GPIO_PIN_0, LL_GPIO_AF_9);
            LL_GPIO_SetAFPin_0_7(GPIOD, LL_GPIO_PIN_1, LL_GPIO_AF_9);
            rhs_hal_can1_rx_pin = &can1_pd0_pin;
            rhs_hal_can1_tx_pin = &can1_pd1_pin;
        }
        else
        {
            /* PG10 not pulled -> CAN1 on PA11/PA12 */
            rhs_hal_gpio_init_ex(&can1_pa11_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
            rhs_hal_gpio_init_ex(&can1_pa12_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
            LL_GPIO_SetAFPin_8_15(GPIOA, LL_GPIO_PIN_11, LL_GPIO_AF_9);
            LL_GPIO_SetAFPin_8_15(GPIOA, LL_GPIO_PIN_12, LL_GPIO_AF_9);
            rhs_hal_can1_rx_pin = &can1_pa11_pin;
            rhs_hal_can1_tx_pin = &can1_pa12_pin;
        }
    }
#elif defined(BMPLC_M)
    if (canHandle->Instance == CAN1)
    {
        __HAL_RCC_CAN1_CLK_ENABLE();
        /* CAN1 GPIO Configuration:
           PB8 -> CAN1_RX, PB9 -> CAN1_TX (AF remap CAN1_2) */
        rhs_hal_gpio_init(&can1_m_rx_pin, RHSGpioModeInput, RHSGpioPullNo, RHSGpioSpeedHigh);
        rhs_hal_gpio_init_ex(&can1_m_tx_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);

        __HAL_AFIO_REMAP_CAN1_2();
    }
#else
#    if defined(STM32F407xx) || defined(STM32F405xx)
    if (canHandle->Instance == CAN1)
    {
        HAL_RCC_CAN1_CLK_ENABLED++;
        if (HAL_RCC_CAN1_CLK_ENABLED == 1)
        {
            __HAL_RCC_CAN1_CLK_ENABLE();
        }

        /* CAN1 GPIO Configuration:
           PD0 -> CAN1_RX, PD1 -> CAN1_TX (AF9) */
        rhs_hal_gpio_init_ex(&can1_f4_rx_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
        rhs_hal_gpio_init_ex(&can1_f4_tx_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
        LL_GPIO_SetAFPin_0_7(GPIOD, LL_GPIO_PIN_0, LL_GPIO_AF_9);
        LL_GPIO_SetAFPin_0_7(GPIOD, LL_GPIO_PIN_1, LL_GPIO_AF_9);
    }
    else if (canHandle->Instance == CAN2)
    {
        __HAL_RCC_CAN2_CLK_ENABLE();
        HAL_RCC_CAN1_CLK_ENABLED++;
        if (HAL_RCC_CAN1_CLK_ENABLED == 1)
        {
            __HAL_RCC_CAN1_CLK_ENABLE();
        }

        /* CAN2 GPIO Configuration:
           PB5 -> CAN2_RX, PB6 -> CAN2_TX (AF9) */
        rhs_hal_gpio_init_ex(&can2_f4_rx_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
        rhs_hal_gpio_init_ex(&can2_f4_tx_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
        LL_GPIO_SetAFPin_0_7(GPIOB, LL_GPIO_PIN_5, LL_GPIO_AF_9);
        LL_GPIO_SetAFPin_0_7(GPIOB, LL_GPIO_PIN_6, LL_GPIO_AF_9);
    }
#    else
#        error "No processor defined or not implemented"
#    endif
#endif
}

void HAL_CAN_MspDeInit(CAN_HandleTypeDef* canHandle)
{
#if defined(BMPLC_XL)
    if (canHandle->Instance == CAN1)
    {
        /* Peripheral clock disable */
        __HAL_RCC_CAN1_CLK_DISABLE();

        /* Deinit the pins selected in MspInit by strap pin PG10:
           PD0/PD1 (PG10 high) or PA11/PA12 (PG10 low) */
        rhs_hal_gpio_init_simple(rhs_hal_can1_rx_pin, RHSGpioModeAnalog);
        rhs_hal_gpio_init_simple(rhs_hal_can1_tx_pin, RHSGpioModeAnalog);
    }
#elif defined(BMPLC_M)
    if (canHandle->Instance == CAN1)
    {
        /* Peripheral clock disable */
        __HAL_RCC_CAN1_CLK_DISABLE();

        /**CAN GPIO Configuration
        PB8     ------> CAN_RX
        PB9     ------> CAN_TX
        */
        rhs_hal_gpio_init_simple(&can1_m_rx_pin, RHSGpioModeAnalog);
        rhs_hal_gpio_init_simple(&can1_m_tx_pin, RHSGpioModeAnalog);
    }
#else
#    if defined(STM32F407xx) || defined(STM32F405xx)

    if (canHandle->Instance == CAN1)
    {
        HAL_RCC_CAN1_CLK_ENABLED--;
        if (HAL_RCC_CAN1_CLK_ENABLED == 0)
        {
            __HAL_RCC_CAN1_CLK_DISABLE();
        }
        rhs_hal_gpio_init_simple(&can1_f4_rx_pin, RHSGpioModeAnalog);
        rhs_hal_gpio_init_simple(&can1_f4_tx_pin, RHSGpioModeAnalog);
    }
    else if (canHandle->Instance == CAN2)
    {
        __HAL_RCC_CAN2_CLK_DISABLE();
        HAL_RCC_CAN1_CLK_ENABLED--;
        if (HAL_RCC_CAN1_CLK_ENABLED == 0)
        {
            __HAL_RCC_CAN1_CLK_DISABLE();
        }
        rhs_hal_gpio_init_simple(&can2_f4_rx_pin, RHSGpioModeAnalog);
        rhs_hal_gpio_init_simple(&can2_f4_tx_pin, RHSGpioModeAnalog);
    }
#    else
#        error "No processor defined or not implemented"
#    endif
#endif
}

static uint8_t get_can_num_interface(CAN_TypeDef* can)
{
    if (can == CAN1)
    {
        return RHSHalCANId1;
    }
#if !defined(BMPLC_XL) && !defined(BMPLC_M)
    else if (can == CAN2)
    {
        return RHSHalCANId2;
    }
#endif
    else
    {
        rhs_crash("No CAN interface");
    }
}

static void print_ecr(CAN_TypeDef* can)
{
    uint32_t ecr     = can->ESR;
    uint8_t  tec     = (ecr >> 16) & 0xFF;
    uint8_t  rec     = (ecr >> 24) & 0xFF;
    uint8_t  lec     = (ecr >> 4) & 0x03;
    uint8_t  can_num = get_can_num_interface(can);

    if (lec == 0b000 && rec == 0 && tec == 0)
    {
        return;
    }

    if (lec == 0b001)
    {
        CAN_LOG_E("CAN%d Stuff error", can_num);
        /* Following the bit stuffing process, if more than five consecutive bits of
    the same level occur on the Bus, a "Stuff Error" is signalled. */
    }
    if (lec == 0b010)
    {
        CAN_LOG_E("CAN%d Form error", can_num);
        /* Form check checks the CAN frame sent/received for a standard
    format. Violation of fixed bit format results in a Form Error. */
    }
    if (lec == 0b011)
    {
        CAN_LOG_E("CAN%d Acknowledgment error", can_num);
        /* An acknowledgment error happens when the transmitter
    doesn’t receive an Acknowledgment (ACK) bit from other nodes
    after transmitting a data frame. */
    }
    if (lec == 0b100)
    {
        CAN_LOG_E(TAG, "CAN%d Bit recessive error", can_num);
        /* This occurs when the transmitter sends a dominant bit (logic ‘0’), but
    sees a recessive bit (logic ‘1’) on the bus. In CAN, a dominant bit
    “overwrites” a recessive one. So, if a transmitter trying to send ‘0’
    sees ‘1’, either another node is transmitting ‘1’ simultaneously, or
    there’s an issue with the transmitter itself.  */
    }
    if (lec == 0b101)
    {
        CAN_LOG_E("CAN%d Bit dominant error", can_num);
        /* This happens when the transmitter sends a recessive bit
    (logic ‘1’), but sees a dominant bit (logic ‘0’) on the bus. This
    means another node is simultaneously transmitting a ‘0’ (which
    dominates on the bus), or there’s a bus driver problem. */
    }
    if (lec == 0b110)
    {
        CAN_LOG_E("CAN%d CRC error", can_num);
        /*  A Cyclic Redundancy Check (CRC) error. */
    }
    if (lec == 0b111)
    {
        CAN_LOG_E("CAN%d Set by software", can_num);
        /* This error isn’t a hardware error detected by the CAN controller
    itself. It’s set by the software for purposes like debugging, testing,
    or handling user-defined exception situations. For instance, it might
    signal invalid data, a timeout, or other software problems. */
    }
    CAN_LOG_E("CAN%d rec: %d, tec: %d", can_num, rec, tec);
}

static void can_sce_callback(void* context)
{
    rhs_assert(context);
    RHSHalCAN*        can        = (RHSHalCAN*) context;
    CAN_TypeDef*      can_handle = can->rcan.handle.Instance;
    uint8_t           can_num    = get_can_num_interface(can_handle);
    RHSHalCANSCEEvent event      = 0;

    uint32_t ecr     = can_handle->ESR;
    uint8_t  new_lec = (uint8_t) ((ecr >> 4) & 0x03);
    uint8_t  new_tec = (uint8_t) ((ecr >> 16) & 0xFF);
    uint8_t  new_rec = (uint8_t) ((ecr >> 24) & 0xFF);
    // An error-passive node with nobody acking it re-raises the exact same error on every retry
    // (thousands/s): every CAN_LOG_E below is gated on the error state actually having changed,
    // so the one-liners here don't flood right alongside print_ecr()'s own detailed report.
    // Side effects (flag clearing, statistics, the `event` bits for sce_callback) stay
    // unconditional -- only the logging volume changes.
    bool state_changed = (new_lec != can->lec) || (new_tec != can->tec) || (new_rec != can->rec);

    if (can_handle->MSR & CAN_MSR_ERRI)
    {
        if (state_changed)
        {
            CAN_LOG_E("CAN%d ERRI", can_num);
        }
        can_handle->MSR = CAN_MSR_ERRI;
        event |= RHSHalCANSCEEventError;
    }
    if (can_handle->MSR & CAN_MSR_WKUI)
    {
        if (state_changed)
        {
            CAN_LOG_E("CAN%d WKUI", can_num);
        }
        can_handle->MSR = CAN_MSR_WKUI;
    }
    if (can_handle->ESR & CAN_ESR_BOFF)
    {
        if (state_changed)
        {
            CAN_LOG_E("CAN%d BOFF", can_num);
        }
        event |= RHSHalCANSCEEventBusOff;
    }
    uint32_t tsr = can_handle->TSR;

    if (tsr & (CAN_TSR_ALST0 | CAN_TSR_ALST1 | CAN_TSR_ALST2 | CAN_TSR_TERR0 | CAN_TSR_TERR1 | CAN_TSR_TERR2))
    {
        can->statistic.tx_errs++;

        if (tsr & (CAN_TSR_ALST0 | CAN_TSR_ALST1 | CAN_TSR_ALST2))
        {
            if (state_changed)
            {
                CAN_LOG_E("CAN%d Arbitration lost", can_num);
            }
        }
        if (tsr & (CAN_TSR_TERR0 | CAN_TSR_TERR1 | CAN_TSR_TERR2))
        {
            // can_handle->TSR = CAN_TSR_ABRQ0;
            // can_handle->TSR = CAN_TSR_ABRQ1;
            // can_handle->TSR = CAN_TSR_ABRQ2;
            if (state_changed)
            {
                CAN_LOG_E("CAN%d Transmission error", can_num);
            }
            if (((can_handle->ESR >> 16) & 0xFF) >= 0x80)
            {
                event |= RHSHalCANSCEEventTXPassive;
            }
        }
    }
    else if (new_lec != 0)
    {
        // A genuine bus/frame error (LEC != "No Error") not attributed to our own TX attempt
        // via TSR -- i.e. noticed on the receive side. The previous blanket "not a TX error"
        // else-branch also counted WKUI-only and BOFF-only SCE interrupts as rx_errs, even
        // though neither is a receive error at all.
        can->statistic.rx_errs++;
    }

    if (state_changed)
    {
        print_ecr(can_handle);
        can->lec = new_lec;
        can->tec = new_tec;
        can->rec = new_rec;
    }

    if (can->sce_callback)
    {
        can->sce_callback(can_num, event, can->sce_context);
    }
}

static void can_rx_callback(void* context)
{
    rhs_assert(context);
    RHSHalCAN*   can        = (RHSHalCAN*) context;
    CAN_TypeDef* can_handle = can->rcan.handle.Instance;
    uint8_t      can_num    = get_can_num_interface(can_handle);

    if (can_handle->RF0R & CAN_RF0R_FOVR0)
    {
        can->statistic.rx_ovfs++;
    }

    if (can->rx_callback)
    {
        can->rx_callback(can_num, can->rx_context);
    }
}

static void can_tx_callback(void* context)
{
    rhs_assert(context);
    RHSHalCAN*   can        = (RHSHalCAN*) context;
    CAN_TypeDef* can_handle = can->rcan.handle.Instance;

    // tx_msgs is counted in rhs_hal_can_tx() itself, synchronously, the same way tx_ovfs
    // already is -- not here, or a caller that also registers rhs_hal_can_tx_cmplt_cb()
    // would double-count every frame.
    if (can_handle->TSR & (CAN_TSR_RQCP0 | CAN_TSR_RQCP1 | CAN_TSR_RQCP2))
    {
        if (can_handle->TSR & CAN_TSR_RQCP0)
        {
            can_handle->TSR = CAN_TSR_RQCP0;
        }
        if (can_handle->TSR & CAN_TSR_RQCP1)
        {
            can_handle->TSR = CAN_TSR_RQCP1;
        }
        if (can_handle->TSR & CAN_TSR_RQCP2)
        {
            can_handle->TSR = CAN_TSR_RQCP2;
        }

        if (can->tx_callback)
        {
            can->tx_callback(can->tx_context);
        }
    }
}

/*********************************** CAN INIT ************************************/

void* rhs_hal_can_get_handle(RHSHalCANId id)
{
    return &rhs_hal_can[id].rcan.handle;
}

bool rhs_hal_can_init(RHSHalCANId id, uint32_t baud)
{
    rhs_assert(rhs_hal_can[id].enabled == false);

    bool started = false;
    switch (id)
    {
    case RHSHalCANId1:
        started = rcan_start(&rhs_hal_can[id].rcan, (uint32_t) CAN1, baud);
        break;
#if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        started = rcan_start(&rhs_hal_can[id].rcan, (uint32_t) CAN2, baud);
        break;
#endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }
    if (!started)
    {
        // No valid bit-timing exists for `baud` on this peripheral's clock -- a clean, recoverable
        // configuration failure, not a programming error, so the caller decides how to report it.
        return false;
    }
    rhs_hal_can[id].enabled = true;
    // rcan starts bxCAN without automatic bus-off management: without ABOM the node stays off the bus for good
    rhs_hal_can[id].rcan.handle.Instance->MCR |= CAN_MCR_ABOM;
    return true;
}

void rhs_hal_can_deinit(RHSHalCANId id)
{
    rhs_assert(rhs_hal_can[id].enabled == true);
    switch (id)
    {
    case RHSHalCANId1:
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN1SCE, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN1Tx, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN1Rx0, NULL, NULL);
        break;
#if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2SCE, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2Tx, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2Rx0, NULL, NULL);
        break;
#endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }
    rcan_stop(&rhs_hal_can[id].rcan);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_ERROR);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_LAST_ERROR_CODE);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_BUSOFF);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_ERROR_PASSIVE);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_ERROR_WARNING);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_TX_MAILBOX_EMPTY);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_RX_FIFO0_MSG_PENDING);
    rhs_hal_can[id].enabled = false;
}

void rhs_hal_can_async_sce(RHSHalCANId id, RHSHalCANAsyncSCECallback callback, void* context)
{
    rhs_assert(rhs_hal_can[id].enabled == true);

    rhs_hal_can[id].sce_callback = callback;
    rhs_hal_can[id].sce_context  = context;

    switch (id)
    {
    case RHSHalCANId1:
        rhs_hal_interrupt_set_isr_ex(RHSHalInterruptIdCAN1SCE,
                                     RHSHalInterruptPriorityLow,
                                     can_sce_callback,
                                     &rhs_hal_can[id]);
        break;
#if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        rhs_hal_interrupt_set_isr_ex(RHSHalInterruptIdCAN2SCE,
                                     RHSHalInterruptPriorityLow,
                                     can_sce_callback,
                                     &rhs_hal_can[id]);
        break;
#endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }

    HAL_CAN_ActivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_ERROR);
    HAL_CAN_ActivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_LAST_ERROR_CODE);
    HAL_CAN_ActivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_BUSOFF);
    // HAL_CAN_ActivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_ERROR_PASSIVE);
    // HAL_CAN_ActivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_ERROR_WARNING);
}

bool rhs_hal_can_tx(RHSHalCANId id, RHSHalCANFrameType* frame)
{
    rhs_assert(rhs_hal_can[id].enabled == true);
    static uint8_t tec = 0;

    tec = (rhs_hal_can[id].rcan.handle.Instance->ESR >> 16) & 0xFF;
    if (rhs_hal_can[id].tec != tec)
    {
        print_ecr(rhs_hal_can[id].rcan.handle.Instance);
        rhs_hal_can[id].tec = tec;
    }
    rcan_frame rcan_frame = {0};

    rcan_frame.id   = frame->id;
    rcan_frame.len  = frame->len;
    rcan_frame.type = frame->type;
    rcan_frame.rtr  = frame->rtr;
    memcpy(rcan_frame.payload, frame->payload, frame->len);
    if (rcan_send(&rhs_hal_can[id].rcan, &rcan_frame) == false)
    {
        rhs_hal_can[id].statistic.tx_ovfs++;
        return false;
    }
    // Counted here, synchronously, rather than in can_tx_callback() (which only runs at all if
    // the caller registers rhs_hal_can_tx_cmplt_cb()) -- otherwise tx_msgs silently stays 0
    // forever for any caller that doesn't, same as usb_bridge_can.c's own CAN backend.
    rhs_hal_can[id].statistic.tx_msgs++;
    return true;
}

void rhs_hal_can_tx_cmplt_cb(RHSHalCANId id, RHSHalCANAsyncTxCallback callback, void* context)
{
    rhs_assert(rhs_hal_can[id].enabled == true);
    rhs_assert(callback);
    rhs_assert(context);

    rhs_hal_can[id].tx_callback = callback;
    rhs_hal_can[id].tx_context  = context;

    switch (id)
    {
    case RHSHalCANId1:
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN1Tx, can_tx_callback, &rhs_hal_can[id]);
        break;
#if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2Tx, can_tx_callback, &rhs_hal_can[id]);
        break;
#endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }

    HAL_CAN_ActivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_TX_MAILBOX_EMPTY);
}

void rhs_hal_can_async_rx_start(RHSHalCANId id, RHSHalCANAsyncRxCallback callback, void* context)
{
    rhs_assert(rhs_hal_can[id].enabled == true);
    rhs_assert(callback);
    rhs_assert(context);

    rhs_hal_can[id].rx_callback = callback;
    rhs_hal_can[id].rx_context  = context;

    switch (id)
    {
    case RHSHalCANId1:
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN1Rx0, can_rx_callback, &rhs_hal_can[id]);
        break;
#if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2Rx0, can_rx_callback, &rhs_hal_can[id]);
        break;
#endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }

    HAL_CAN_ActivateNotification(&rhs_hal_can[id].rcan.handle, CAN_IT_RX_FIFO0_MSG_PENDING);
}

bool rhs_hal_can_rx(RHSHalCANId id, RHSHalCANFrameType* frame)
{
    rhs_assert(rhs_hal_can[id].enabled == true);
    static uint8_t rec = 0;
    rec                = (rhs_hal_can[id].rcan.handle.Instance->ESR >> 24) & 0xFF;
    if (rhs_hal_can[id].rec != rec)
    {
        print_ecr(rhs_hal_can[id].rcan.handle.Instance);
        rhs_hal_can[id].rec = rec;
    }

    rcan_frame rcan_frame = {0};

    if (rcan_receive(&rhs_hal_can[id].rcan, &rcan_frame) == false)
    {
        return false;
    }
    frame->id   = rcan_frame.id;
    frame->len  = rcan_frame.len;
    frame->type = rcan_frame.type;
    frame->rtr  = rcan_frame.rtr;
    memcpy(frame->payload, rcan_frame.payload, rcan_frame.len);
    rhs_hal_can[id].statistic.rx_msgs++;
    return true;
}

RHSHalCANStatistic rhs_hal_can_get_statistic(RHSHalCANId id)
{
    rhs_assert(id < RHSHalCANIdMax);
    return rhs_hal_can[id].statistic;
}

#endif  // defined(RCAN_BACKEND_BXCAN)
