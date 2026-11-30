#include <rhs_hal_interrupt.h>

#if defined(STM32F765xx)
#    include "stm32f765xx.h"
#    include "stm32f7xx_ll_rcc.h"
#elif defined(STM32F407xx) || defined(STM32F405xx)
#    include "stm32f4xx.h"
#    include "stm32f4xx_ll_rcc.h"
#elif defined(STM32F103xE)
#    include "stm32f103xe.h"
#    include "stm32f1xx_ll_rcc.h"
#elif defined(STM32G0B1xx)
#    include "stm32g0b1xx.h"
#    include "stm32g0xx_ll_rcc.h"
#endif

#if defined(TINYUSB)
#    include "tusb.h"
#endif

#include "rhs.h"

#define RHS_HAL_INTERRUPT_DEFAULT_PRIORITY (configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY + 5)

#if defined(STM32G0B1xx)
#    define RHS_HAL_INTERRUPT_ACCOUNT_START() const uint32_t _isr_start = TIM2->CNT;
#    define RHS_HAL_INTERRUPT_ACCOUNT_END()                   \
        const uint32_t _time_in_isr = TIM2->CNT - _isr_start; \
        rhs_hal_interrupt.counter_time_in_isr_total += _time_in_isr;
#else
#    define RHS_HAL_INTERRUPT_ACCOUNT_START() const uint32_t _isr_start = DWT->CYCCNT;
#    define RHS_HAL_INTERRUPT_ACCOUNT_END()                     \
        const uint32_t _time_in_isr = DWT->CYCCNT - _isr_start; \
        rhs_hal_interrupt.counter_time_in_isr_total += _time_in_isr;
#endif

typedef struct
{
    RHSHalInterruptISR isr;
    void*              context;
} RHSHalInterruptISRPair;

typedef struct
{
    RHSHalInterruptISRPair isr[RHSHalInterruptIdMax];
    uint32_t               counter_time_in_isr_total;
} RHSHalIterrupt;

static RHSHalIterrupt rhs_hal_interrupt = {};

const IRQn_Type rhs_hal_interrupt_irqn[RHSHalInterruptIdMax] = {

#if defined(BMPLC_XL)
    /* CAN */
    [RHSHalInterruptIdCAN1Rx0] = CAN1_RX0_IRQn,
    [RHSHalInterruptIdCAN1SCE] = CAN1_SCE_IRQn,
    [RHSHalInterruptIdCAN1Tx]  = CAN1_TX_IRQn,
    /* UART */
    [RHSHalInterruptIdUsart3] = USART3_IRQn,
    [RHSHalInterruptIdUart5]  = UART5_IRQn,
    [RHSHalInterruptIdUsart6] = USART6_IRQn,

    /* DMA */
    [RHSHalInterruptIdDMA1Stream3] = DMA1_Stream3_IRQn,
    [RHSHalInterruptIdDMA1Stream1] = DMA1_Stream1_IRQn,
    [RHSHalInterruptIdDMA2Stream1] = DMA2_Stream1_IRQn,
    [RHSHalInterruptIdDMA2Stream6] = DMA2_Stream6_IRQn,
#elif defined(BMPLC_M)
    /* CAN */
    [RHSHalInterruptIdCAN1Rx0] = CAN1_RX0_IRQn,
    [RHSHalInterruptIdCAN1SCE] = CAN1_SCE_IRQn,
    [RHSHalInterruptIdCAN1Tx]  = CAN1_TX_IRQn,
    /* UART */
    [RHSHalInterruptIdUsart3] = USART3_IRQn,
    [RHSHalInterruptIdUart4]  = UART4_IRQn,
    [RHSHalInterruptIdUart5]  = UART5_IRQn,
    /* DMA */
    [RHSHalInterruptIdDMA1Channel2] = DMA1_Channel2_IRQn,
    [RHSHalInterruptIdDMA1Channel3] = DMA1_Channel3_IRQn,
    [RHSHalInterruptIdDMA2Channel3] = DMA2_Channel3_IRQn,
    /* DMA2 Channel4/5 share one NVIC line on this family (RM0008) -- no DMA2_Channel5_IRQn
     * exists; Channel4 is unused here, see DMA2_Channel4_5_IRQHandler() below. */
    [RHSHalInterruptIdDMA2Channel5] = DMA2_Channel4_5_IRQn,
#else

#    if defined(STM32F765xx)
    /* CAN */
    [RHSHalInterruptIdCAN1Rx0] = CAN1_RX0_IRQn,
    [RHSHalInterruptIdCAN1SCE] = CAN1_SCE_IRQn,
    [RHSHalInterruptIdCAN1Tx]  = CAN1_TX_IRQn,
    [RHSHalInterruptIdCAN2Rx0] = CAN2_RX0_IRQn,
    [RHSHalInterruptIdCAN2SCE] = CAN2_SCE_IRQn,
    [RHSHalInterruptIdCAN2Tx]  = CAN2_TX_IRQn,
    /* UART */
    [RHSHalInterruptIdUsart3] = USART3_IRQn,
    [RHSHalInterruptIdUart5]  = UART5_IRQn,
    [RHSHalInterruptIdUsart6] = USART6_IRQn,

    /* DMA */
    [RHSHalInterruptIdDMA1Stream3] = DMA1_Stream3_IRQn,
    [RHSHalInterruptIdDMA2Stream1] = DMA2_Stream1_IRQn,
    [RHSHalInterruptIdDMA2Stream6] = DMA2_Stream6_IRQn,
#    elif defined(STM32F407xx) || defined(STM32F405xx)
    /* CAN */
    [RHSHalInterruptIdCAN1Rx0] = CAN1_RX0_IRQn,
    [RHSHalInterruptIdCAN1SCE] = CAN1_SCE_IRQn,
    [RHSHalInterruptIdCAN1Tx]  = CAN1_TX_IRQn,
    [RHSHalInterruptIdCAN2Rx0] = CAN2_RX0_IRQn,
    [RHSHalInterruptIdCAN2SCE] = CAN2_SCE_IRQn,
    [RHSHalInterruptIdCAN2Tx]  = CAN2_TX_IRQn,
#    elif defined(STM32F103xE)
    /* CAN */
    [RHSHalInterruptIdCAN1Rx0] = CAN1_RX0_IRQn,
    [RHSHalInterruptIdCAN1SCE] = CAN1_SCE_IRQn,
    [RHSHalInterruptIdCAN1Tx]  = CAN1_TX_IRQn,
    /* UART */
    [RHSHalInterruptIdUsart3] = USART3_IRQn,
#    elif defined(STM32G0B1xx)
    [RHSHalInterruptIdUSB_UCPD1_2] = USB_UCPD1_2_IRQn,
    [RHSHalInterruptIdFDCANIT0]    = TIM16_FDCAN_IT0_IRQn,

#    endif
#endif
};

__attribute__((always_inline)) inline static void rhs_hal_interrupt_call(RHSHalInterruptId index)
{
    const RHSHalInterruptISRPair* isr_descr = &rhs_hal_interrupt.isr[index];

    RHS_HAL_INTERRUPT_ACCOUNT_START();
    if (isr_descr->isr != NULL)
        isr_descr->isr(isr_descr->context);
    RHS_HAL_INTERRUPT_ACCOUNT_END();
}

__attribute__((always_inline)) inline static void rhs_hal_interrupt_enable(RHSHalInterruptId index, uint16_t priority)
{
    NVIC_SetPriority(rhs_hal_interrupt_irqn[index], NVIC_EncodePriority(NVIC_GetPriorityGrouping(), priority, 0));
    NVIC_EnableIRQ(rhs_hal_interrupt_irqn[index]);
}

__attribute__((always_inline)) inline static void rhs_hal_interrupt_clear_pending(RHSHalInterruptId index)
{
    NVIC_ClearPendingIRQ(rhs_hal_interrupt_irqn[index]);
}

__attribute__((always_inline)) inline static void rhs_hal_interrupt_get_pending(RHSHalInterruptId index)
{
    NVIC_GetPendingIRQ(rhs_hal_interrupt_irqn[index]);
}

__attribute__((always_inline)) inline static void rhs_hal_interrupt_set_pending(RHSHalInterruptId index)
{
    NVIC_SetPendingIRQ(rhs_hal_interrupt_irqn[index]);
}

__attribute__((always_inline)) inline static void rhs_hal_interrupt_disable(RHSHalInterruptId index)
{
    NVIC_DisableIRQ(rhs_hal_interrupt_irqn[index]);
}

void rhs_hal_interrupt_init(void)
{
    NVIC_SetPriority(SVCall_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 0, 0));
    NVIC_SetPriority(PendSV_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 15, 0));
}

void rhs_hal_interrupt_set_isr(RHSHalInterruptId index, RHSHalInterruptISR isr, void* context)
{
    rhs_hal_interrupt_set_isr_ex(index, RHSHalInterruptPriorityNormal, isr, context);
}

void rhs_hal_interrupt_set_isr_ex(RHSHalInterruptId       index,
                                  RHSHalInterruptPriority priority,
                                  RHSHalInterruptISR      isr,
                                  void*                   context)
{
    rhs_assert(index < RHSHalInterruptIdMax);
    rhs_assert((priority >= RHSHalInterruptPriorityLowest && priority <= RHSHalInterruptPriorityHighest) ||
               priority == RHSHalInterruptPriorityKamiSama);

    uint16_t real_priority = RHS_HAL_INTERRUPT_DEFAULT_PRIORITY - priority;

    RHSHalInterruptISRPair* isr_descr = &rhs_hal_interrupt.isr[index];
    if (isr)
    {
        // Pre ISR set
        rhs_assert(isr_descr->isr == NULL);
    }
    else
    {
        // Pre ISR clear
        rhs_hal_interrupt_disable(index);
        rhs_hal_interrupt_clear_pending(index);
    }

    isr_descr->isr     = isr;
    isr_descr->context = context;
    __DMB();

    if (isr)
    {
        // Post ISR set
        rhs_hal_interrupt_clear_pending(index);
        rhs_hal_interrupt_enable(index, real_priority);
    }
    else
    {
        // Post ISR clear
    }
}

#if defined(STM32F765xx) || defined(STM32F407xx) || defined(STM32F405xx)
void OTG_FS_IRQHandler(void)
{
#    if defined(TINYUSB)
    tud_int_handler(0);
#    endif
}
#endif

#if defined(STM32F765xx)
/* CAN 1 RX0 */
void CAN1_RX0_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN1Rx0);
}

void CAN1_SCE_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN1SCE);
}

void CAN1_TX_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN1Tx);
}

#    if !defined(BMPLC_XL)

/* CAN 2 RX0 */
void CAN2_RX0_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN2Rx0);
}

void CAN2_SCE_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN2SCE);
}

void CAN2_TX_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN2Tx);
}

#    endif

/* USART 3 */
void USART3_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdUsart3);
}

/* USART 6 -- rhs_hal_serial RS485. Was entirely missing: RHSHalInterruptIdUsart6 was mapped
 * to USART6_IRQn in the table above, but with no handler calling rhs_hal_interrupt_call()
 * for it, USART6's vector fell through to the CMSIS Default_Handler, so RXNE never reached
 * rhs_hal_rs485_rx_irq_callback() -- byte-mode RS485 RX on BMPLC_XL never worked. */
void USART6_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdUsart6);
}

/* DMA 1 */
void DMA1_Stream3_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdDMA1Stream3);
}

/* rhs_hal_serial: RS232 (USART3) RX */
void DMA1_Stream1_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdDMA1Stream1);
}

/* DMA 2 */
void DMA2_Stream1_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdDMA2Stream1);
}

void DMA2_Stream6_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdDMA2Stream6);
}

#elif defined(STM32F407xx) || defined(STM32F405xx)

/* CAN 1 RX0 */
void CAN1_RX0_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN1Rx0);
}

void CAN1_SCE_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN1SCE);
}

void CAN1_TX_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN1Tx);
}

/* CAN 2 RX0 */
void CAN2_RX0_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN2Rx0);
}

void CAN2_SCE_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN2SCE);
}

void CAN2_TX_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN2Tx);
}

#elif defined(STM32F103xE)

extern void HW_IPCC_Tx_Handler(void);
extern void HW_IPCC_Rx_Handler(void);

void USB_LP_CAN1_RX0_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN1Rx0);
#    if defined(TINYUSB)
    if (tud_inited())
    {
        tud_int_handler(0);
    }
#    endif
}

void USB_HP_CAN1_TX_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN1Tx);
#    if defined(TINYUSB)
    if (tud_inited())
    {
        tud_int_handler(0);
    }
#    endif
}

void USBWakeUp_IRQHandler(void)
{
#    if defined(TINYUSB)
    tud_int_handler(0);
#    endif
}

/* CAN 1 RX0 */
void CAN1_SCE_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdCAN1SCE);
}

/* USART 3 */
void USART3_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdUsart3);
}

/* UART 4 */
void UART4_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdUart4);
}

/* UART 5 */
void UART5_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdUart5);
}

/* DMA 1: rhs_hal_serial RS232 (USART3) TX/RX */
void DMA1_Channel2_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdDMA1Channel2);
}

void DMA1_Channel3_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdDMA1Channel3);
}

/* DMA 2: rhs_hal_serial RS422 (UART4) RX/TX -- UART4 is the only non-USART1/2/3 peripheral
 * with DMA on this family (RM0008); UART5 has no DMA support at all, hence RS485/M staying
 * IRQ-only. */
void DMA2_Channel3_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdDMA2Channel3);
}

/* Channel4 and Channel5 share this one NVIC line on STM32F103 (RM0008) -- nothing in this
 * project uses Channel4, so dispatching unconditionally to Channel5's registered callback
 * is correct as-is; revisit if a future Channel4 user needs to share this vector too. */
void DMA2_Channel4_5_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdDMA2Channel5);
}

#elif defined(STM32G0B1xx)

void USB_UCPD1_2_IRQHandler(void)
{
#    if defined(TINYUSB)
    tud_int_handler(0);
#    endif
}

/* FDCAN interrupt line 0 (TIM16 is not used) */
void TIM16_FDCAN_IT0_IRQHandler(void)
{
    rhs_hal_interrupt_call(RHSHalInterruptIdFDCANIT0);
}
#endif

/* ---------------------------------------------------------------------------
 * Fault handlers — naked entry points capture the exception frame (r0-xPSR
 * stacked by hardware) BEFORE any C prologue shifts SP, then hand off to a
 * small C helper that stores the frame pointer and calls rhs_crash().
 * -------------------------------------------------------------------------*/

__attribute__((used)) static void hardfault_handler_c(uint32_t* frame)
{
    rhs_set_fault_frame(frame);
    rhs_crash("HardFault");
}

__attribute__((naked)) void HardFault_Handler(void)
{
#if defined(STM32G0B1xx)
    /* Cortex-M0+: ARMv6-M has no IT blocks and TST only accepts registers */
    __asm volatile("MOVS  R0, #4                  \n"
                   "MOV   R1, LR                  \n"
                   "TST   R1, R0                  \n"
                   "BEQ   1f                      \n"
                   "MRS   R0, PSP                 \n"
                   "B     hardfault_handler_c     \n"
                   "1:                            \n"
                   "MRS   R0, MSP                 \n"
                   "B     hardfault_handler_c     \n");
#else
    __asm volatile("TST    LR, #4       \n"
                   "ITE    EQ           \n"
                   "MRSEQ  R0, MSP      \n"
                   "MRSNE  R0, PSP      \n"
                   "B      hardfault_handler_c \n");
#endif
}

#if !defined(STM32G0B1xx)
/* BusFault does not exist on Cortex-M0+; all faults escalate to HardFault */
__attribute__((used)) static void busfault_handler_c(uint32_t* frame)
{
    rhs_set_fault_frame(frame);
    rhs_crash("BusFault");
}

__attribute__((naked)) void BusFault_Handler(void)
{
    __asm volatile("TST    LR, #4        \n"
                   "ITE    EQ            \n"
                   "MRSEQ  R0, MSP       \n"
                   "MRSNE  R0, PSP       \n"
                   "B      busfault_handler_c \n");
}
#endif /* !STM32G0B1xx */

#if !defined(STM32G0B1xx)
/* UsageFault does not exist on Cortex-M0+; all faults escalate to HardFault */
__attribute__((used)) static void usagefault_handler_c(uint32_t* frame)
{
    rhs_set_fault_frame(frame);
    rhs_crash("UsageFault");
}

__attribute__((naked)) void UsageFault_Handler(void)
{
    __asm volatile("TST    LR, #4           \n"
                   "ITE    EQ               \n"
                   "MRSEQ  R0, MSP          \n"
                   "MRSNE  R0, PSP          \n"
                   "B      usagefault_handler_c \n");
}
#endif /* !STM32G0B1xx */

void DebugMon_Handler(void) {}

void NMI_Handler(void)
{
    if (LL_RCC_IsActiveFlag_HSECSS())
    {
        LL_RCC_ClearFlag_HSECSS();
        /* HSE CSS fired: resetting system */
        NVIC_SystemReset();
    }
}

#if !defined(STM32G0B1xx)
/* MemManage (MPU fault) does not exist on Cortex-M0+; all faults escalate to
 * HardFault */
__attribute__((used)) static void memmanage_handler_c(uint32_t* frame)
{
    rhs_set_fault_frame(frame);
    rhs_crash("MemManage");
}

__attribute__((naked)) void MemManage_Handler(void)
{
    __asm volatile("TST    LR, #4           \n"
                   "ITE    EQ               \n"
                   "MRSEQ  R0, MSP          \n"
                   "MRSNE  R0, PSP          \n"
                   "B      memmanage_handler_c \n");
}
#endif /* !STM32G0B1xx */

// Potential space-saver for updater build
const char* rhs_hal_interrupt_get_name(uint8_t exception_number)
{
    int32_t id = (int32_t) exception_number - 16;

    switch (id)
    {
        //     case NonMaskableInt_IRQn:
        //         return "NMI";
        //     case MemoryManagement_IRQn:
        //         return "MemMgmt";
        //     case BusFault_IRQn:
        //         return "BusFault";
        //     case UsageFault_IRQn:
        //         return "UsageFault";
        //     case SVCall_IRQn:
        //         return "SVC";
        //     case DebugMonitor_IRQn:
        //         return "DebugMon";
        //     case PendSV_IRQn:
        //         return "PendSV";
        //     case SysTick_IRQn:
        //         return "SysTick";
        //     case WWDG_IRQn:
        //         return "WWDG";
        //     case PVD_IRQn:
        //         return "PVD";
        // #if !defined(STM32F103xE)
        //     case TAMP_STAMP_IRQn:
        //         return "TAMP_STAMP";
        //     case RTC_WKUP_IRQn:
        //         return "RTC_WKUP";
        // #endif
        //     case FLASH_IRQn:
        //         return "FLASH";
        //     case RCC_IRQn:
        //         return "RCC";
    default:
        return NULL;
    }
}

uint32_t rhs_hal_interrupt_get_time_in_isr_total(void)
{
    return rhs_hal_interrupt.counter_time_in_isr_total;
}
