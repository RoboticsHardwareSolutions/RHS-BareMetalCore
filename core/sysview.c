#ifdef RHS_SYSVIEW

#include "sysview.h"
#include "FreeRTOS.h"
#include "SEGGER_SYSVIEW.h"

#ifndef RHS_SYSVIEW_DEVICE_NAME
#define RHS_SYSVIEW_DEVICE_NAME "STM32"
#endif

extern const SEGGER_SYSVIEW_OS_API SYSVIEW_X_OS_TraceAPI;

static void _cbSendSystemDesc(void)
{
    SEGGER_SYSVIEW_SendSysDesc("N=rhs,D=" RHS_SYSVIEW_DEVICE_NAME ",O=FreeRTOS");
}

void rhs_sysview_init(void)
{
    /* DWT->CYCCNT (SEGGER_SYSVIEW_GET_TIMESTAMP) must already be running —
     * rhs_hal_cortex_init_early() enables it, so this must run after
     * rhs_hal_init(), not from rhs_init(). */
    SEGGER_SYSVIEW_Init(configCPU_CLOCK_HZ, configCPU_CLOCK_HZ, &SYSVIEW_X_OS_TraceAPI, _cbSendSystemDesc);

    /* SEGGER_SYSVIEW_Init() alone does not emit anything: real SystemView
     * normally starts recording itself, by sending a "start" command over
     * the RTT down-channel once a human clicks "Start Recording" in the
     * desktop app. There is no such host here, so the target has to start
     * itself, or the up-buffer just sits at WrOff=0 forever. */
    SEGGER_SYSVIEW_Start();
}

#endif
