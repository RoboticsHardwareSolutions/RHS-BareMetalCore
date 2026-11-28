#pragma once

#if defined(STM32F767xx) || defined(STM32F765xx) || defined(STM32F072xB) || defined(STM32F091xC) || \
    defined(STM32F103xB) || defined(STM32F429xx) || defined(STM32F407xx) || defined(STM32F103xE)
#    define RHS_HAL_CAN_BACKEND_BXCAN 1
#elif defined(STM32G474xx) || defined(STM32G0B1xx)
#    define RHS_HAL_CAN_BACKEND_BXCANFD 1
#endif
