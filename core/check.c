#include <stdbool.h>
#include <string.h>
#include "check.h"
#include "stdint.h"
#include "common.h"
#include "kernel.h"
#include "rhs_hal_power.h"
#include "SEGGER_RTT.h"
#if defined(TIMESTAMPER_RTC)
#    include "rhs_hal_rtc.h"
#endif

#if defined(STM32F765xx)
#    include "stm32f7xx.h"
#elif defined(STM32F407xx) || defined(STM32F405xx)
#    include "stm32f4xx.h"
#elif defined(STM32F103xE)
#    include "stm32f1xx.h"
#elif defined(STM32G0B1xx)
#    include "stm32g0xx.h"
#endif

typedef struct __attribute__((packed))
{
    uint32_t r0;
    uint32_t r1;
    uint32_t r2;
    uint32_t r3;
    uint32_t r12;
    uint32_t lr;
    uint32_t pc;
    uint32_t psr;
} stack_ptr_t;

/* Exception frame pointer captured by a naked fault entry before any C stack
 * activity.  NULL when the crash originates from a software assert. */
static uint32_t* rhs_fault_frame = NULL;

void rhs_set_fault_frame(uint32_t* frame)
{
    rhs_fault_frame = frame;
}

static void rhs_save_stack_info(void)
{
    if (rhs_fault_frame != NULL)
    {
        const stack_ptr_t* f = (const stack_ptr_t*) rhs_fault_frame;
        /* SEGGER_RTT_printf(), not printf(): this can run from a real
         * HardFault/BusFault/UsageFault/MemManage exception (see
         * rhs_hal_interrupt.c), where touching newlib's shared _reent (or its
         * lazy stdio-buffer _malloc_r()) is unsafe - same reasoning as
         * log.c's ISR path. */
        SEGGER_RTT_printf(0,
                           "r0=%08lX r1=%08lX r2=%08lX r3=%08lX r12=%08lX lr=%08lX pc=%08lX psr=%08lX\n",
                           (unsigned long) f->r0,
                           (unsigned long) f->r1,
                           (unsigned long) f->r2,
                           (unsigned long) f->r3,
                           (unsigned long) f->r12,
                           (unsigned long) f->lr,
                           (unsigned long) f->pc,
                           (unsigned long) f->psr);

        if (rhs_log_save)
            rhs_log_save("r0=%08lX r1=%08lX r2=%08lX r3=%08lX r12=%08lX lr=%08lX pc=%08lX psr=%08lX",
                         (unsigned long) f->r0,
                         (unsigned long) f->r1,
                         (unsigned long) f->r2,
                         (unsigned long) f->r3,
                         (unsigned long) f->r12,
                         (unsigned long) f->lr,
                         (unsigned long) f->pc,
                         (unsigned long) f->psr);
    }
}

_Noreturn void __rhs_crash_implementation(const char* file, int line, char* m)
{
    __disable_irq();

    static volatile bool in_crash = false;
    if (in_crash)
    {
        rhs_hal_power_reset();
        __builtin_unreachable();
    }
    in_crash = true;

    if (rhs_crash_action)
        rhs_crash_action();

    bool isr = RHS_IS_IRQ_MODE();

    if (!isr)
    {
    }

    const char* last_separator = strrchr(file, '/');
    if (last_separator != NULL)
    {
        file = last_separator + 1;
    }
#if defined(TIMESTAMPER_RTC)
    {
        datetime_t datetime;
        rhs_hal_rtc_get_datetime(&datetime);
        if (rhs_log_save)
        {
            rhs_log_save("%04u-%02u-%02u %02u:%02u:%02u: msg: %s. file: %s, line: %d;",
                         (uint32_t) datetime.year,
                         (uint32_t) datetime.month,
                         (uint32_t) datetime.day,
                         (uint32_t) datetime.hours,
                         (uint32_t) datetime.minutes,
                         (uint32_t) datetime.seconds,
                         m,
                         file,
                         line);
        }
    }
#else
    if (rhs_log_save)
    {
        rhs_log_save("%u: msg: %s. file: %s, line: %d;", rhs_get_tick(), m, file, line);
    }
#endif
    rhs_save_stack_info();
    /* Deliberately bypass RHS_LOG_D/rhs_log_print_format here: that path
     * takes the log mutex (or, with IRQs already disabled, silently skips
     * printing if the mutex is held) and can drop this message on a
     * reentrant crash.
     *
     * SEGGER_RTT_printf(), not printf(): __rhs_crash_implementation runs
     * directly as HardFault_Handler/BusFault_Handler/UsageFault_Handler/
     * MemManage_Handler on a real fault (rhs_hal_interrupt.c), i.e. with
     * RHS_IS_IRQ_MODE() true for the whole function, not just IRQ-masked -
     * newlib's printf()/vprintf() touch the shared, per-task _reent (and can
     * lazily malloc() a stdio buffer on first use), neither safe here, same
     * as log.c's ISR path. It also avoids a hang on the software-assert
     * path: this function keeps IRQs disabled (__disable_irq() above) for
     * its whole duration, so if printf() ever needed memmgr.c's
     * newlib_malloc_mutex, rhs_mutex_acquire()'s blocking wait could never
     * be satisfied - the scheduler can't tick with interrupts globally
     * masked. SEGGER_RTT_printf() touches neither _reent nor any mutex. */
    SEGGER_RTT_printf(0,
                       "%u:\t[D][Assert]:\tMessage: %s. Called from file: %s, line: %d\n",
                       rhs_get_tick(),
                       m,
                       file,
                       line);

// Halt CPU (breakpoint) when hitting error, only apply for Cortex M0, M0+, M3, M4, M7, M33, M55
#if defined(__ARM_ARCH_6M__) || defined(__ARM_ARCH_7M__) || defined(__ARM_ARCH_7EM__) ||                           \
    defined(__ARM_ARCH_8M_MAIN__) || defined(__ARM_ARCH_8_1M_MAIN__) || defined(__ARM6M__) || defined(__ARM7M__) || \
    defined(__ARM7EM__) || defined(__ARM8M_MAINLINE__) || defined(__ARM8EM_MAINLINE__)
    bool debug = false;
#    if defined(CoreDebug) && defined(CoreDebug_DHCSR_C_DEBUGEN_Msk)
    debug = (CoreDebug->DHCSR & CoreDebug_DHCSR_C_DEBUGEN_Msk) != 0U;
#    else
    volatile uint32_t* ARM_CM_DHCSR = ((volatile uint32_t*) 0xE000EDF0UL); /* Cortex M CoreDebug->DHCSR */
    debug                           = (0u != ((*ARM_CM_DHCSR) & 1UL));
#    endif
    if (debug)
        __asm("BKPT #0\n");

#elif defined(__riscv) && !defined(ESP_PLATFORM)
    __asm("ebreak\n");

#elif defined(_mips)
    __asm("sdbbp 0");

#else // For other architectures infinite loop is used to halt the CPU, 
    for (;;)
    {
    }
#endif
    rhs_hal_power_reset();
    
    __builtin_unreachable();
}


