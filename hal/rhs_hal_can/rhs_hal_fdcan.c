/* FDCAN backend (STM32G0B1), classic CAN frames only. Interrupts don't go through HAL_FDCAN_IRQHandler:
 * rhs_hal_interrupt calls can_isr() directly, same callback model as the bxCAN backend. */
#include "rhs_hal_can_backend.h"

#if defined(RHS_HAL_CAN_BACKEND_BXCANFD)

#    include "stdbool.h"
#    include "rhs.h"
#    include "rhs_hal_can.h"
#    include "rhs_hal_can_timing.h"
#    include "rhs_hal.h"

#    define TAG "rhs_hal_can"

/* G0B1 board: FDCAN1 RX PB8, TX PB9 (AF3) */
static const RHSGpioPin can1_rx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_8};
static const RHSGpioPin can1_tx_pin = {.port = GPIOB, .pin = LL_GPIO_PIN_9};

#    define CAN_RX_ITS (FDCAN_IT_RX_FIFO0_NEW_MESSAGE | FDCAN_IT_RX_FIFO0_MESSAGE_LOST)
#    define CAN_TX_ITS (FDCAN_IT_TX_COMPLETE)
/* Error state changes only: an interrupt per protocol error (PEA) fires on every error frame, tens of thousands per
 * second on a broken bus. Errors are counted from ECR.CEL instead, see can_count_errors(). */
#    define CAN_SCE_ITS (FDCAN_IT_BUS_OFF | FDCAN_IT_ERROR_PASSIVE | FDCAN_IT_ERROR_WARNING)

typedef struct
{
    bool                      enabled;
    bool                      isr_set;
    FDCAN_HandleTypeDef       handle;
    uint8_t                   lec;
    uint8_t                   tec; /**< TEC at the last can_count_errors(), tells TX errors from RX errors */
    RHSHalCANAsyncRxCallback  rx_callback;
    void*                     rx_context;
    RHSHalCANAsyncTxCallback  tx_callback;
    void*                     tx_context;
    RHSHalCANAsyncSCECallback sce_callback;
    void*                     sce_context;
    RHSHalCANStatistic        statistic;
} RHSHalCAN;

static RHSHalCAN rhs_hal_can[RHSHalCANIdMax] = {0};

void HAL_FDCAN_MspInit(FDCAN_HandleTypeDef* handle)
{
    if (handle->Instance == FDCAN1)
    {
        /* bx_canfd computes the bit timing from PCLK1 */
        __HAL_RCC_FDCAN_CONFIG(RCC_FDCANCLKSOURCE_PCLK1);
        __HAL_RCC_FDCAN_CLK_ENABLE();

        rhs_hal_gpio_init_ex(&can1_rx_pin,
                             RHSGpioModeAltFunctionPushPull,
                             RHSGpioPullNo,
                             RHSGpioSpeedHigh,
                             RHSGpioAltFnFDCAN1);
        rhs_hal_gpio_init_ex(&can1_tx_pin,
                             RHSGpioModeAltFunctionPushPull,
                             RHSGpioPullNo,
                             RHSGpioSpeedHigh,
                             RHSGpioAltFnFDCAN1);
    }
}

void HAL_FDCAN_MspDeInit(FDCAN_HandleTypeDef* handle)
{
    if (handle->Instance == FDCAN1)
    {
        __HAL_RCC_FDCAN_CLK_DISABLE();
        rhs_hal_gpio_init_simple(&can1_rx_pin, RHSGpioModeAnalog);
        rhs_hal_gpio_init_simple(&can1_tx_pin, RHSGpioModeAnalog);
    }
}

/* Add the errors logged by the controller since the last call (ECR.CEL, cleared on read, saturates at 255) to the
 * statistic: TX errors when the transmit error counter went up, RX errors otherwise. Call with interrupts masked. */
static void can_count_errors(RHSHalCAN* can)
{
    uint32_t ecr    = can->handle.Instance->ECR;
    uint32_t errors = (ecr & FDCAN_ECR_CEL) >> FDCAN_ECR_CEL_Pos;
    uint8_t  tec    = (uint8_t) (ecr & FDCAN_ECR_TEC);
    if (tec > can->tec)
    {
        can->statistic.tx_errs += errors;
    }
    else
    {
        can->statistic.rx_errs += errors;
    }
    can->tec = tec;
}

static void can_isr(void* context)
{
    rhs_assert(context);
    RHSHalCAN*           can      = (RHSHalCAN*) context;
    FDCAN_GlobalTypeDef* instance = can->handle.Instance;

    uint32_t ir  = instance->IR & instance->IE;
    instance->IR = ir;  // write 1 to clear, before the callbacks so a frame arriving meanwhile raises the IRQ again

    if (ir & FDCAN_IR_RF0L)
    {
        can->statistic.rx_ovfs++;
    }
    if (ir & FDCAN_IR_TC)
    {
        // tx_msgs is counted in rhs_hal_can_tx() itself, synchronously, the same way tx_ovfs
        // already is -- not here, or a caller that also registers rhs_hal_can_tx_cmplt_cb()
        // would double-count every frame.
        if (can->tx_callback)
        {
            can->tx_callback(can->tx_context);
        }
    }
    if (ir & (FDCAN_IR_BO | FDCAN_IR_EP | FDCAN_IR_EW))
    {
        can_count_errors(can);
        uint32_t          psr   = instance->PSR;
        RHSHalCANSCEEvent event = 0;

        can->lec = (uint8_t) (psr & FDCAN_PSR_LEC);
        if (psr & FDCAN_PSR_BO)
        {
            event |= RHSHalCANSCEEventBusOff;
            // Bus-off sets CCCR.INIT: clearing it starts the recovery, the node is back on the bus after
            // 129 x 11 recessive bits (RM0444 FDCAN "Bus-Off recovery")
            instance->CCCR &= ~FDCAN_CCCR_INIT;
        }
        if (psr & FDCAN_PSR_EP)
        {
            event |= (instance->ECR & FDCAN_ECR_RP) ? RHSHalCANSCEEventRXPassive : RHSHalCANSCEEventTXPassive;
        }
        if (psr & FDCAN_PSR_EW)
        {
            event |= RHSHalCANSCEEventError;
        }
        if (can->sce_callback)
        {
            can->sce_callback(RHSHalCANId1, event, can->sce_context);
        }
    }
    if (ir & FDCAN_IR_RF0N)
    {
        /* One RF0N for any number of frames: let the callback read every frame that is in the FIFO now */
        uint32_t pending = instance->RXF0S & FDCAN_RXF0S_F0FL;
        for (uint32_t i = 0; i < pending && can->rx_callback; i++)
        {
            can->rx_callback(RHSHalCANId1, can->rx_context);
        }
    }
}

static void can_activate(RHSHalCANId id, uint32_t its, uint32_t buffer_its)
{
    if (!rhs_hal_can[id].isr_set)
    {
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdFDCANIT0, can_isr, &rhs_hal_can[id]);
        rhs_hal_can[id].isr_set = true;
    }
    rhs_assert(HAL_FDCAN_ActivateNotification(&rhs_hal_can[id].handle, its, buffer_its) == HAL_OK);
}

static bool can_start(FDCAN_HandleTypeDef* handle, FDCAN_GlobalTypeDef* instance, uint32_t baud)
{
    handle->Instance          = instance;
    handle->Init.ClockDivider = FDCAN_CLOCK_DIV1;
    handle->Init.FrameFormat  = FDCAN_FRAME_CLASSIC;
    handle->Init.Mode         = FDCAN_MODE_NORMAL;

    handle->Init.AutoRetransmission = ENABLE;
    handle->Init.TransmitPause      = DISABLE;
    handle->Init.ProtocolException  = DISABLE;

    handle->Init.StdFiltersNbr   = 1;
    handle->Init.ExtFiltersNbr   = 1;
    handle->Init.TxFifoQueueMode = FDCAN_TX_FIFO_OPERATION;

    if ((READ_REG(RCC->CCIPR2) & RCC_CCIPR2_FDCANSEL_Msk) != RCC_FDCANCLKSOURCE_PCLK1)
    {
        return false;
    }

    RHSHalCANTiming timing = {0};
    if (!rhs_hal_can_calculate_timing(HAL_RCC_GetPCLK1Freq(), baud, &timing))
    {
        return false;
    }
    handle->Init.NominalPrescaler     = timing.prescaler;
    handle->Init.NominalSyncJumpWidth = timing.sjw;
    handle->Init.NominalTimeSeg1      = timing.bs1;
    handle->Init.NominalTimeSeg2      = timing.bs2;

    /* Classic-frame only: the data phase is unused, kept at its minimum valid configuration. */
    handle->Init.DataPrescaler     = 1;
    handle->Init.DataSyncJumpWidth = 1;
    handle->Init.DataTimeSeg1      = 1;
    handle->Init.DataTimeSeg2      = 1;

    if (HAL_FDCAN_Init(handle) != HAL_OK)
    {
        return false;
    }

    /* No accepted-ID list/notification is configured by this module -- can_activate() (ISR-driven)
       is how notifications get enabled, so neither is set up here, matching this module's behavior. */

    return HAL_FDCAN_Start(handle) == HAL_OK;
}

static void can_stop(FDCAN_HandleTypeDef* handle)
{
    HAL_FDCAN_AbortTxRequest(handle, FDCAN_TX_BUFFER0 | FDCAN_TX_BUFFER1 | FDCAN_TX_BUFFER2);
    HAL_FDCAN_Stop(handle);
    HAL_FDCAN_DeInit(handle);
}

static bool can_send(FDCAN_HandleTypeDef* handle, RHSHalCANFrameType* frame)
{
    FDCAN_TxHeaderTypeDef tx_header = {0};

    if (frame->type == FrameTypeStdID)
    {
        if (frame->id > 0x7FFU)
        {
            return false;
        }
        tx_header.IdType = FDCAN_STANDARD_ID;
    }
    else if (frame->type == FrameTypeExtID)
    {
        tx_header.IdType = FDCAN_EXTENDED_ID;
    }
    else
    {
        return false;
    }

    tx_header.TxFrameType         = frame->rtr ? FDCAN_REMOTE_FRAME : FDCAN_DATA_FRAME;
    tx_header.DataLength          = frame->len;
    tx_header.ErrorStateIndicator = FDCAN_ESI_PASSIVE;
    tx_header.BitRateSwitch       = FDCAN_BRS_OFF;
    tx_header.FDFormat            = FDCAN_CLASSIC_CAN;
    tx_header.Identifier          = frame->id;

    if (HAL_FDCAN_GetTxFifoFreeLevel(handle) == 0)
    {
        return false;
    }

    return HAL_FDCAN_AddMessageToTxFifoQ(handle, &tx_header, frame->payload) == HAL_OK;
}

static bool can_receive(FDCAN_HandleTypeDef* handle, RHSHalCANFrameType* frame)
{
    uint32_t fifo;
    if (HAL_FDCAN_GetRxFifoFillLevel(handle, FDCAN_RX_FIFO0) != 0)
    {
        fifo = FDCAN_RX_FIFO0;
    }
    else if (HAL_FDCAN_GetRxFifoFillLevel(handle, FDCAN_RX_FIFO1) != 0)
    {
        fifo = FDCAN_RX_FIFO1;
    }
    else
    {
        return false;
    }

    FDCAN_RxHeaderTypeDef rx_header = {0};
    if (HAL_FDCAN_GetRxMessage(handle, fifo, &rx_header, frame->payload) != HAL_OK)
    {
        return false;
    }

    frame->id   = rx_header.Identifier;
    frame->len  = rx_header.DataLength;
    frame->type = (rx_header.IdType == FDCAN_EXTENDED_ID) ? FrameTypeExtID : FrameTypeStdID;
    frame->rtr  = rx_header.RxFrameType == FDCAN_REMOTE_FRAME;
    return true;
}

void* rhs_hal_can_get_handle(RHSHalCANId id)
{
    return &rhs_hal_can[id].handle;
}

bool rhs_hal_can_init(RHSHalCANId id, uint32_t baud)
{
    rhs_assert(id == RHSHalCANId1);
    rhs_assert(rhs_hal_can[id].enabled == false);

    if (!can_start(&rhs_hal_can[id].handle, FDCAN1, baud))
    {
        // No valid bit-timing exists for `baud` on this peripheral's clock -- a clean, recoverable
        // configuration failure, not a programming error, so the caller decides how to report it.
        return false;
    }
    rhs_hal_can[id].enabled = true;
    // Bus-off recovery in can_isr(), also without an SCE callback
    can_activate(id, FDCAN_IT_BUS_OFF, 0);
    return true;
}

void rhs_hal_can_deinit(RHSHalCANId id)
{
    rhs_assert(id == RHSHalCANId1);
    rhs_assert(rhs_hal_can[id].enabled == true);

    if (rhs_hal_can[id].isr_set)
    {
        rhs_hal_interrupt_set_isr(RHSHalInterruptIdFDCANIT0, NULL, NULL);
        rhs_hal_can[id].isr_set = false;
    }
    HAL_FDCAN_DeactivateNotification(&rhs_hal_can[id].handle, CAN_RX_ITS | CAN_TX_ITS | CAN_SCE_ITS);
    can_stop(&rhs_hal_can[id].handle);

    rhs_hal_can[id].rx_callback  = NULL;
    rhs_hal_can[id].tx_callback  = NULL;
    rhs_hal_can[id].sce_callback = NULL;
    rhs_hal_can[id].enabled      = false;
}

void rhs_hal_can_async_sce(RHSHalCANId id, RHSHalCANAsyncSCECallback callback, void* context)
{
    rhs_assert(id == RHSHalCANId1);
    rhs_assert(rhs_hal_can[id].enabled == true);

    rhs_hal_can[id].sce_callback = callback;
    rhs_hal_can[id].sce_context  = context;
    can_activate(id, CAN_SCE_ITS, 0);
}

bool rhs_hal_can_tx(RHSHalCANId id, RHSHalCANFrameType* frame)
{
    rhs_assert(id == RHSHalCANId1);
    rhs_assert(rhs_hal_can[id].enabled == true);

    if (can_send(&rhs_hal_can[id].handle, frame) == false)
    {
        rhs_hal_can[id].statistic.tx_ovfs++;
        return false;
    }
    // Counted here, synchronously, rather than in can_isr()'s FDCAN_IR_TC branch (which only
    // runs at all if the caller registers rhs_hal_can_tx_cmplt_cb()) -- otherwise tx_msgs
    // silently stays 0 forever for any caller that doesn't, same as usb_bridge_can.c's own
    // CAN backend.
    rhs_hal_can[id].statistic.tx_msgs++;
    return true;
}

void rhs_hal_can_tx_cmplt_cb(RHSHalCANId id, RHSHalCANAsyncTxCallback callback, void* context)
{
    rhs_assert(id == RHSHalCANId1);
    rhs_assert(rhs_hal_can[id].enabled == true);
    rhs_assert(callback);
    rhs_assert(context);

    rhs_hal_can[id].tx_callback = callback;
    rhs_hal_can[id].tx_context  = context;
    can_activate(id, CAN_TX_ITS, FDCAN_TX_BUFFER0 | FDCAN_TX_BUFFER1 | FDCAN_TX_BUFFER2);
}

void rhs_hal_can_async_rx_start(RHSHalCANId id, RHSHalCANAsyncRxCallback callback, void* context)
{
    rhs_assert(id == RHSHalCANId1);
    rhs_assert(rhs_hal_can[id].enabled == true);
    rhs_assert(callback);
    rhs_assert(context);

    rhs_hal_can[id].rx_callback = callback;
    rhs_hal_can[id].rx_context  = context;
    can_activate(id, CAN_RX_ITS, 0);
}

bool rhs_hal_can_rx(RHSHalCANId id, RHSHalCANFrameType* frame)
{
    rhs_assert(id == RHSHalCANId1);
    rhs_assert(rhs_hal_can[id].enabled == true);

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
    RHSHalCANStatistic statistic;
    RHS_CRITICAL_ENTER();
    if (rhs_hal_can[id].enabled)
    {
        can_count_errors(&rhs_hal_can[id]);
    }
    statistic = rhs_hal_can[id].statistic;
    RHS_CRITICAL_EXIT();
    return statistic;
}

#endif  // defined(RHS_HAL_CAN_BACKEND_BXCANFD)
