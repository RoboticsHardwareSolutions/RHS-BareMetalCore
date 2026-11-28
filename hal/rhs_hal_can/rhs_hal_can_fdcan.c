/* rhs_hal_can for the FDCAN peripheral (STM32G0B1), classic CAN frames only.
 * rcan (bx_canfd backend) configures, starts and stops the peripheral and moves frames in and out of the message RAM.
 * Interrupts do not go through HAL_FDCAN_IRQHandler: rhs_hal_interrupt calls can_isr(), which keeps the same
 * callback model as the bxCAN implementation (rx callback -> rhs_hal_can_rx() per pending frame).
 * Bus-off recovers automatically, like bxCAN with ABOM: the bus-off interrupt is always on and clears CCCR.INIT. */
#include "rcan.h"

#if defined(RCAN_BACKEND_BXCANFD)

#    include "stdbool.h"
#    include "rhs.h"
#    include "rhs_hal_can.h"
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
    rcan                      rcan;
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

        rhs_hal_gpio_init_ex(&can1_rx_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
        rhs_hal_gpio_init_ex(&can1_tx_pin, RHSGpioModeAltFunctionPushPull, RHSGpioPullNo, RHSGpioSpeedHigh, RHSGpioAltFnUnused);
        LL_GPIO_SetAFPin_8_15(GPIOB, LL_GPIO_PIN_8, LL_GPIO_AF_3);
        LL_GPIO_SetAFPin_8_15(GPIOB, LL_GPIO_PIN_9, LL_GPIO_AF_3);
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
    uint32_t ecr    = can->rcan.handle.Instance->ECR;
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
    FDCAN_GlobalTypeDef* instance = can->rcan.handle.Instance;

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
    rhs_assert(HAL_FDCAN_ActivateNotification(&rhs_hal_can[id].rcan.handle, its, buffer_its) == HAL_OK);
}

/*********************************** CAN INIT ************************************/

void* rhs_hal_can_get_handle(RHSHalCANId id)
{
    return &rhs_hal_can[id].rcan.handle;
}

bool rhs_hal_can_init(RHSHalCANId id, uint32_t baud)
{
    rhs_assert(id == RHSHalCANId1);
    rhs_assert(rhs_hal_can[id].enabled == false);

    if (!rcan_start(&rhs_hal_can[id].rcan, (uint32_t) FDCAN1, baud))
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
    HAL_FDCAN_DeactivateNotification(&rhs_hal_can[id].rcan.handle, CAN_RX_ITS | CAN_TX_ITS | CAN_SCE_ITS);
    rcan_stop(&rhs_hal_can[id].rcan);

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

#endif  // defined(RCAN_BACKEND_BXCANFD)
