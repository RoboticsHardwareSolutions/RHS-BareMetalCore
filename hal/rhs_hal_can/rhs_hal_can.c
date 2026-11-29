/* bxCAN backend (STM32F1/F4/F7). FDCAN is in rhs_hal_fdcan.c. */
#include "rhs_hal_can_backend.h"

#if defined(RHS_HAL_CAN_BACKEND_BXCAN)

#    include "stdbool.h"
#    include "rhs.h"
#    include "rhs_hal_can.h"
#    include "rhs_hal_can_timing.h"
#    include "rhs_hal_gpio.h"
#    include "rhs_hal.h"

#    define TAG "rhs_hal_can"

#    define CAN_LOG_E(...) RHS_LOG_E(TAG, __VA_ARGS__)
#    ifndef CAN_LOG_E
#        define CAN_LOG_E(...)
#    endif

typedef struct
{
    bool                      enabled;
    CAN_HandleTypeDef         handle;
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

#    if defined(BMPLC_XL)
/* CAN1 pins are selected at runtime by strap pin PG10: low -> PA11/PA12, high -> PD0/PD1.
   Remembered here so MspDeInit deinits whichever pair MspInit actually configured. */
static const RHSGpioPin  can1_strap_pin      = {.port = GPIOG, .pin = LL_GPIO_PIN_10};
static const RHSGpioPin  can1_pd0_pin        = {.port = GPIOD, .pin = LL_GPIO_PIN_0};
static const RHSGpioPin  can1_pd1_pin        = {.port = GPIOD, .pin = LL_GPIO_PIN_1};
static const RHSGpioPin  can1_pa11_pin       = {.port = GPIOA, .pin = LL_GPIO_PIN_11};
static const RHSGpioPin  can1_pa12_pin       = {.port = GPIOA, .pin = LL_GPIO_PIN_12};
static const RHSGpioPin* rhs_hal_can1_rx_pin = &can1_pa11_pin;
static const RHSGpioPin* rhs_hal_can1_tx_pin = &can1_pa12_pin;
#    elif defined(BMPLC_M)
/* CAN1 fixed on PB8 (RX) / PB9 (TX); F103 has no per-pin AF register, so the peripheral is
   selected by the AFIO remap below instead. */
static const RHSGpioPin can1_m_rx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_8};
static const RHSGpioPin can1_m_tx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_9};
#    elif defined(STM32F407xx) || defined(STM32F405xx)
static const RHSGpioPin can1_f4_rx_pin = {.port = GPIOD, .pin = LL_GPIO_PIN_0};
static const RHSGpioPin can1_f4_tx_pin = {.port = GPIOD, .pin = LL_GPIO_PIN_1};
static const RHSGpioPin can2_f4_rx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_5};
static const RHSGpioPin can2_f4_tx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_6};
#    endif

void HAL_CAN_MspInit(CAN_HandleTypeDef* canHandle)
{
#    if defined(BMPLC_XL)
    if (canHandle->Instance == CAN1)
    {
        __HAL_RCC_CAN1_CLK_ENABLE();

        rhs_hal_gpio_init(&can1_strap_pin, RHSGpioModeInput, RHSGpioPullDown, RHSGpioSpeedHigh);
        if (rhs_hal_gpio_read(&can1_strap_pin))
        {
            rhs_hal_gpio_init_ex(&can1_pd0_pin,
                                 RHSGpioModeAltFunctionPushPull,
                                 RHSGpioPullNo,
                                 RHSGpioSpeedHigh,
                                 RHSGpioAltFnCAN1);
            rhs_hal_gpio_init_ex(&can1_pd1_pin,
                                 RHSGpioModeAltFunctionPushPull,
                                 RHSGpioPullNo,
                                 RHSGpioSpeedHigh,
                                 RHSGpioAltFnCAN1);
            rhs_hal_can1_rx_pin = &can1_pd0_pin;
            rhs_hal_can1_tx_pin = &can1_pd1_pin;
        }
        else
        {
            rhs_hal_gpio_init_ex(&can1_pa11_pin,
                                 RHSGpioModeAltFunctionPushPull,
                                 RHSGpioPullNo,
                                 RHSGpioSpeedHigh,
                                 RHSGpioAltFnCAN1);
            rhs_hal_gpio_init_ex(&can1_pa12_pin,
                                 RHSGpioModeAltFunctionPushPull,
                                 RHSGpioPullNo,
                                 RHSGpioSpeedHigh,
                                 RHSGpioAltFnCAN1);
            rhs_hal_can1_rx_pin = &can1_pa11_pin;
            rhs_hal_can1_tx_pin = &can1_pa12_pin;
        }
    }
#    elif defined(BMPLC_M)
    if (canHandle->Instance == CAN1)
    {
        __HAL_RCC_CAN1_CLK_ENABLE();
        rhs_hal_gpio_init(&can1_m_rx_pin, RHSGpioModeInput, RHSGpioPullNo, RHSGpioSpeedHigh);
        rhs_hal_gpio_init_ex(&can1_m_tx_pin,
                             RHSGpioModeAltFunctionPushPull,
                             RHSGpioPullNo,
                             RHSGpioSpeedHigh,
                             RHSGpioAltFnUnused);
        __HAL_AFIO_REMAP_CAN1_2();
    }
#    else
#        if defined(STM32F407xx) || defined(STM32F405xx)
    if (canHandle->Instance == CAN1)
    {
        HAL_RCC_CAN1_CLK_ENABLED++;
        if (HAL_RCC_CAN1_CLK_ENABLED == 1)
        {
            __HAL_RCC_CAN1_CLK_ENABLE();
        }
        rhs_hal_gpio_init_ex(&can1_f4_rx_pin,
                             RHSGpioModeAltFunctionPushPull,
                             RHSGpioPullNo,
                             RHSGpioSpeedHigh,
                             RHSGpioAltFnCAN1);
        rhs_hal_gpio_init_ex(&can1_f4_tx_pin,
                             RHSGpioModeAltFunctionPushPull,
                             RHSGpioPullNo,
                             RHSGpioSpeedHigh,
                             RHSGpioAltFnCAN1);
    }
    else if (canHandle->Instance == CAN2)
    {
        __HAL_RCC_CAN2_CLK_ENABLE();
        HAL_RCC_CAN1_CLK_ENABLED++;
        if (HAL_RCC_CAN1_CLK_ENABLED == 1)
        {
            __HAL_RCC_CAN1_CLK_ENABLE();
        }
        rhs_hal_gpio_init_ex(&can2_f4_rx_pin,
                             RHSGpioModeAltFunctionPushPull,
                             RHSGpioPullNo,
                             RHSGpioSpeedHigh,
                             RHSGpioAltFnCAN2);
        rhs_hal_gpio_init_ex(&can2_f4_tx_pin,
                             RHSGpioModeAltFunctionPushPull,
                             RHSGpioPullNo,
                             RHSGpioSpeedHigh,
                             RHSGpioAltFnCAN2);
    }
#        else
#            error "No processor defined or not implemented"
#        endif
#    endif
}

void HAL_CAN_MspDeInit(CAN_HandleTypeDef* canHandle)
{
#    if defined(BMPLC_XL)
    if (canHandle->Instance == CAN1)
    {
        __HAL_RCC_CAN1_CLK_DISABLE();
        rhs_hal_gpio_init_simple(rhs_hal_can1_rx_pin, RHSGpioModeAnalog);
        rhs_hal_gpio_init_simple(rhs_hal_can1_tx_pin, RHSGpioModeAnalog);
    }
#    elif defined(BMPLC_M)
    if (canHandle->Instance == CAN1)
    {
        __HAL_RCC_CAN1_CLK_DISABLE();
        rhs_hal_gpio_init_simple(&can1_m_rx_pin, RHSGpioModeAnalog);
        rhs_hal_gpio_init_simple(&can1_m_tx_pin, RHSGpioModeAnalog);
    }
#    else
#        if defined(STM32F407xx) || defined(STM32F405xx)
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
#        else
#            error "No processor defined or not implemented"
#        endif
#    endif
}

static uint8_t get_can_num_interface(CAN_TypeDef* can)
{
    if (can == CAN1)
    {
        return RHSHalCANId1;
    }
#    if !defined(BMPLC_XL) && !defined(BMPLC_M)
    else if (can == CAN2)
    {
        return RHSHalCANId2;
    }
#    endif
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

    switch (lec)
    {
    case 0b001:
        CAN_LOG_E("CAN%d Stuff error", can_num);
        break;
    case 0b010:
        CAN_LOG_E("CAN%d Form error", can_num);
        break;
    case 0b011:
        CAN_LOG_E("CAN%d Acknowledgment error", can_num);
        break;
    case 0b100:
        CAN_LOG_E("CAN%d Bit recessive error", can_num);
        break;
    case 0b101:
        CAN_LOG_E("CAN%d Bit dominant error", can_num);
        break;
    case 0b110:
        CAN_LOG_E("CAN%d CRC error", can_num);
        break;
    case 0b111:
        CAN_LOG_E("CAN%d Set by software", can_num);
        break;
    default:
        break;
    }
    CAN_LOG_E("CAN%d rec: %d, tec: %d", can_num, rec, tec);
}

static void can_sce_callback(void* context)
{
    rhs_assert(context);
    RHSHalCAN*        can        = (RHSHalCAN*) context;
    CAN_TypeDef*      can_handle = can->handle.Instance;
    uint8_t           can_num    = get_can_num_interface(can_handle);
    RHSHalCANSCEEvent event      = 0;

    uint32_t ecr     = can_handle->ESR;
    uint8_t  new_lec = (uint8_t) ((ecr >> 4) & 0x03);
    uint8_t  new_tec = (uint8_t) ((ecr >> 16) & 0xFF);
    uint8_t  new_rec = (uint8_t) ((ecr >> 24) & 0xFF);
    /* An error-passive node with nobody acking it re-raises the same SCE condition thousands of
       times a second: logging is gated on the error state actually changing, everything else below
       (flags, statistics, `event`) stays unconditional. */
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

        if (tsr & (CAN_TSR_ALST0 | CAN_TSR_ALST1 | CAN_TSR_ALST2) && state_changed)
        {
            CAN_LOG_E("CAN%d Arbitration lost", can_num);
        }
        if (tsr & (CAN_TSR_TERR0 | CAN_TSR_TERR1 | CAN_TSR_TERR2))
        {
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
        /* A bus/frame error not attributed to our own TX attempt (TSR clear) -- noticed on the
           receive side. */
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
    CAN_TypeDef* can_handle = can->handle.Instance;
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
    CAN_TypeDef* can_handle = can->handle.Instance;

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

        /* tx_msgs is counted synchronously in rhs_hal_can_tx(), not here -- here would only run
           for a caller that also registers rhs_hal_can_tx_cmplt_cb(), double-counting every frame. */
        if (can->tx_callback)
        {
            can->tx_callback(can->tx_context);
        }
    }
}

/* Bit-segment/SJW values from rhs_hal_can_calculate_timing() are plain tick counts; bxCAN's HAL
   Init fields take its own CAN_BSx_nTQ/CAN_SJW_nTQ enum constants (pre-shifted register bit
   patterns, not the tick count itself), hence this lookup. */
static bool can_convert_bs_to_hal(RHSHalCANTiming* timing, uint32_t* hal_bs1, uint32_t* hal_bs2, uint32_t* hal_sjw)
{
    switch (timing->bs2)
    {
    case 1:
        *hal_bs2 = CAN_BS2_1TQ;
        break;
    case 2:
        *hal_bs2 = CAN_BS2_2TQ;
        break;
    case 3:
        *hal_bs2 = CAN_BS2_3TQ;
        break;
    case 4:
        *hal_bs2 = CAN_BS2_4TQ;
        break;
    case 5:
        *hal_bs2 = CAN_BS2_5TQ;
        break;
    case 6:
        *hal_bs2 = CAN_BS2_6TQ;
        break;
    case 7:
        *hal_bs2 = CAN_BS2_7TQ;
        break;
    case 8:
        *hal_bs2 = CAN_BS2_8TQ;
        break;
    default:
        return false;
    }

    switch (timing->bs1)
    {
    case 1:
        *hal_bs1 = CAN_BS1_1TQ;
        break;
    case 2:
        *hal_bs1 = CAN_BS1_2TQ;
        break;
    case 3:
        *hal_bs1 = CAN_BS1_3TQ;
        break;
    case 4:
        *hal_bs1 = CAN_BS1_4TQ;
        break;
    case 5:
        *hal_bs1 = CAN_BS1_5TQ;
        break;
    case 6:
        *hal_bs1 = CAN_BS1_6TQ;
        break;
    case 7:
        *hal_bs1 = CAN_BS1_7TQ;
        break;
    case 8:
        *hal_bs1 = CAN_BS1_8TQ;
        break;
    case 9:
        *hal_bs1 = CAN_BS1_9TQ;
        break;
    case 10:
        *hal_bs1 = CAN_BS1_10TQ;
        break;
    case 11:
        *hal_bs1 = CAN_BS1_11TQ;
        break;
    case 12:
        *hal_bs1 = CAN_BS1_12TQ;
        break;
    case 13:
        *hal_bs1 = CAN_BS1_13TQ;
        break;
    case 14:
        *hal_bs1 = CAN_BS1_14TQ;
        break;
    case 15:
        *hal_bs1 = CAN_BS1_15TQ;
        break;
    case 16:
        *hal_bs1 = CAN_BS1_16TQ;
        break;
    default:
        return false;
    }

    switch (timing->sjw)
    {
    case 1:
        *hal_sjw = CAN_SJW_1TQ;
        break;
    case 2:
        *hal_sjw = CAN_SJW_2TQ;
        break;
    case 3:
        *hal_sjw = CAN_SJW_3TQ;
        break;
    case 4:
        *hal_sjw = CAN_SJW_4TQ;
        break;
    default:
        return false;
    }
    return true;
}

/* No accepted-ID list is configured -- mask 0 under IDMASK accepts every ID, i.e. unfiltered
   reception. FilterBank is picked per chip because bxCAN shares one bank of filters between
   CAN1/CAN2/CAN3; each instance must claim a disjoint bank. */
static bool can_set_filter(CAN_HandleTypeDef* handle)
{
    CAN_FilterTypeDef sFilterConfig = {0};

#    if defined(STM32F091xC)
    if (handle->Instance == CAN)
    {
        sFilterConfig.FilterBank = 1;
    }
#    elif defined(STM32F767xx) || defined(STM32F765xx) || defined(STM32F072xB) || defined(STM32F103xB)
#        if defined(CAN2)
    if (handle->Instance == CAN2)
    {
        sFilterConfig.FilterBank = 1;
    }
#        elif defined(CAN3)
    if (handle->Instance == CAN3)
    {
        sFilterConfig.FilterBank = 2;
    }
#        else
    if (handle->Instance == CAN1)
    {
        sFilterConfig.FilterBank = 0;
    }
#        endif
#    elif defined(STM32F407xx) || defined(STM32F429xx)
    if (handle->Instance == CAN2)
    {
        sFilterConfig.FilterBank = 1;
    }
    if (handle->Instance == CAN1)
    {
        sFilterConfig.FilterBank = 0;
    }
#    elif defined(STM32F103xB)
    if (handle->Instance == CAN1)
    {
        sFilterConfig.FilterBank = 0;
    }
#    endif

    sFilterConfig.FilterIdHigh         = 0;
    sFilterConfig.FilterIdLow          = 0;
    sFilterConfig.FilterMaskIdHigh     = 0;
    sFilterConfig.FilterMaskIdLow      = 0;
    sFilterConfig.FilterScale          = CAN_FILTERSCALE_32BIT;
    sFilterConfig.FilterMode           = CAN_FILTERMODE_IDMASK;
    sFilterConfig.FilterFIFOAssignment = CAN_RX_FIFO0;
    sFilterConfig.FilterActivation     = ENABLE;
    sFilterConfig.SlaveStartFilterBank = 0;

    return HAL_CAN_ConfigFilter(handle, &sFilterConfig) == HAL_OK;
}

static bool can_start(CAN_HandleTypeDef* handle, CAN_TypeDef* instance, uint32_t baud)
{
    handle->Instance                  = instance;
    handle->Init.Mode                 = CAN_MODE_NORMAL;
    handle->Init.TimeTriggeredMode    = DISABLE;
    handle->Init.AutoBusOff           = DISABLE;
    handle->Init.AutoWakeUp           = DISABLE;
    handle->Init.AutoRetransmission   = ENABLE;
    handle->Init.ReceiveFifoLocked    = DISABLE;
    handle->Init.TransmitFifoPriority = ENABLE;

    RHSHalCANTiming timing = {0};
    if (!rhs_hal_can_calculate_timing(HAL_RCC_GetPCLK1Freq(), baud, &timing))
    {
        return false;
    }

    uint32_t hal_bs1, hal_bs2, hal_sjw;
    if (!can_convert_bs_to_hal(&timing, &hal_bs1, &hal_bs2, &hal_sjw))
    {
        return false;
    }

    handle->Init.Prescaler     = timing.prescaler;
    handle->Init.SyncJumpWidth = hal_sjw;
    handle->Init.TimeSeg1      = hal_bs1;
    handle->Init.TimeSeg2      = hal_bs2;

    if (HAL_CAN_Init(handle) != HAL_OK)
    {
        return false;
    }

    if (!can_set_filter(handle))
    {
        return false;
    }

    if (HAL_CAN_Start(handle) != HAL_OK)
    {
        return false;
    }

    /* Without ABOM the node stays off the bus for good after bus-off. */
    handle->Instance->MCR |= CAN_MCR_ABOM;
    return true;
}

static void can_stop(CAN_HandleTypeDef* handle)
{
    HAL_CAN_AbortTxRequest(handle, CAN_TX_MAILBOX0 | CAN_TX_MAILBOX1 | CAN_TX_MAILBOX2);
    HAL_CAN_Stop(handle);
    HAL_CAN_DeInit(handle);
}

static bool can_send(CAN_HandleTypeDef* handle, RHSHalCANFrameType* frame)
{
    CAN_TxHeaderTypeDef tx_header = {0};

    if (frame->type == FrameTypeStdID)
    {
        if (frame->id > 0x7FFU)
        {
            return false;
        }
        tx_header.IDE   = CAN_ID_STD;
        tx_header.StdId = frame->id;
    }
    else if (frame->type == FrameTypeExtID)
    {
        tx_header.IDE   = CAN_ID_EXT;
        tx_header.ExtId = frame->id;
    }
    else
    {
        return false;
    }

    tx_header.RTR                = frame->rtr ? CAN_RTR_REMOTE : CAN_RTR_DATA;
    tx_header.DLC                = frame->len;
    tx_header.TransmitGlobalTime = DISABLE;

    if (HAL_CAN_GetTxMailboxesFreeLevel(handle) == 0)
    {
        return false;
    }

    uint32_t mbox;
    return HAL_CAN_AddTxMessage(handle, &tx_header, frame->payload, &mbox) == HAL_OK;
}

/* Picks whichever FIFO has more pending frames, favoring FIFO0 on a tie (but only when non-empty) --
   load-bearing for correct draining under RX overflow, not an arbitrary choice. */
static bool can_receive(CAN_HandleTypeDef* handle, RHSHalCANFrameType* frame)
{
    uint32_t nfifo0 = HAL_CAN_GetRxFifoFillLevel(handle, CAN_RX_FIFO0);
    uint32_t nfifo1 = HAL_CAN_GetRxFifoFillLevel(handle, CAN_RX_FIFO1);
    uint32_t fifo;

    if (nfifo0 < nfifo1)
    {
        fifo = CAN_RX_FIFO1;
    }
    else if (nfifo0 > nfifo1 || (nfifo0 == nfifo1 && nfifo1 != 0))
    {
        fifo = CAN_RX_FIFO0;
    }
    else
    {
        return false;
    }

    CAN_RxHeaderTypeDef rx_header = {0};
    if (HAL_CAN_GetRxMessage(handle, fifo, &rx_header, frame->payload) != HAL_OK)
    {
        return false;
    }

    if (rx_header.IDE == CAN_ID_STD)
    {
        frame->type = FrameTypeStdID;
        frame->id   = rx_header.StdId;
    }
    else
    {
        frame->type = FrameTypeExtID;
        frame->id   = rx_header.ExtId;
    }
    frame->len = rx_header.DLC;
    frame->rtr = rx_header.RTR == CAN_RTR_REMOTE;
    return true;
}

void* rhs_hal_can_get_handle(RHSHalCANId id)
{
    return &rhs_hal_can[id].handle;
}

bool rhs_hal_can_init(RHSHalCANId id, uint32_t baud)
{
    rhs_assert(rhs_hal_can[id].enabled == false);

    bool started = false;
    switch (id)
    {
    case RHSHalCANId1:
        started = can_start(&rhs_hal_can[id].handle, CAN1, baud);
        break;
#    if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        started = can_start(&rhs_hal_can[id].handle, CAN2, baud);
        break;
#    endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }
    if (!started)
    {
        /* No valid bit-timing for `baud` on this clock -- a recoverable configuration failure,
           not a programming error, so the caller decides how to report it. */
        return false;
    }
    rhs_hal_can[id].enabled = true;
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
#    if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2SCE, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2Tx, NULL, NULL);
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2Rx0, NULL, NULL);
        break;
#    endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }
    can_stop(&rhs_hal_can[id].handle);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].handle, CAN_IT_ERROR);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].handle, CAN_IT_LAST_ERROR_CODE);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].handle, CAN_IT_BUSOFF);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].handle, CAN_IT_ERROR_PASSIVE);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].handle, CAN_IT_ERROR_WARNING);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].handle, CAN_IT_TX_MAILBOX_EMPTY);
    HAL_CAN_DeactivateNotification(&rhs_hal_can[id].handle, CAN_IT_RX_FIFO0_MSG_PENDING);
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
#    if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        rhs_hal_interrupt_set_isr_ex(RHSHalInterruptIdCAN2SCE,
                                     RHSHalInterruptPriorityLow,
                                     can_sce_callback,
                                     &rhs_hal_can[id]);
        break;
#    endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }

    HAL_CAN_ActivateNotification(&rhs_hal_can[id].handle, CAN_IT_ERROR);
    HAL_CAN_ActivateNotification(&rhs_hal_can[id].handle, CAN_IT_LAST_ERROR_CODE);
    HAL_CAN_ActivateNotification(&rhs_hal_can[id].handle, CAN_IT_BUSOFF);
}

bool rhs_hal_can_tx(RHSHalCANId id, RHSHalCANFrameType* frame)
{
    rhs_assert(rhs_hal_can[id].enabled == true);
    static uint8_t tec = 0;

    tec = (rhs_hal_can[id].handle.Instance->ESR >> 16) & 0xFF;
    if (rhs_hal_can[id].tec != tec)
    {
        print_ecr(rhs_hal_can[id].handle.Instance);
        rhs_hal_can[id].tec = tec;
    }
    if (can_send(&rhs_hal_can[id].handle, frame) == false)
    {
        rhs_hal_can[id].statistic.tx_ovfs++;
        return false;
    }
    /* Counted here, synchronously, rather than in can_tx_callback() -- that only runs if the
       caller also registers rhs_hal_can_tx_cmplt_cb(), which would otherwise leave tx_msgs at 0
       for callers that don't. */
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
#    if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2Tx, can_tx_callback, &rhs_hal_can[id]);
        break;
#    endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }

    HAL_CAN_ActivateNotification(&rhs_hal_can[id].handle, CAN_IT_TX_MAILBOX_EMPTY);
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
#    if !defined(BMPLC_XL) && !defined(BMPLC_M)
    case RHSHalCANId2:
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdCAN2Rx0, can_rx_callback, &rhs_hal_can[id]);
        break;
#    endif
    case RHSHalCANIdMax:
    default:
        rhs_crash("No CAN interface");
    }

    HAL_CAN_ActivateNotification(&rhs_hal_can[id].handle, CAN_IT_RX_FIFO0_MSG_PENDING);
}

bool rhs_hal_can_rx(RHSHalCANId id, RHSHalCANFrameType* frame)
{
    rhs_assert(rhs_hal_can[id].enabled == true);
    static uint8_t rec = 0;
    rec                = (rhs_hal_can[id].handle.Instance->ESR >> 24) & 0xFF;
    if (rhs_hal_can[id].rec != rec)
    {
        print_ecr(rhs_hal_can[id].handle.Instance);
        rhs_hal_can[id].rec = rec;
    }

    if (can_receive(&rhs_hal_can[id].handle, frame) == false)
    {
        return false;
    }
    rhs_hal_can[id].statistic.rx_msgs++;
    return true;
}

RHSHalCANStatistic rhs_hal_can_get_statistic(RHSHalCANId id)
{
    rhs_assert(id < RHSHalCANIdMax);
    return rhs_hal_can[id].statistic;
}

#endif  // defined(RHS_HAL_CAN_BACKEND_BXCAN)
