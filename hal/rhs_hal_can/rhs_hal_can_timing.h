#pragma once
#include "stdbool.h"
#include "stdint.h"

typedef struct
{
    uint16_t prescaler;
    uint32_t sjw;
    uint32_t bs1;
    uint32_t bs2;
} RHSHalCANTiming;

bool rhs_hal_can_calculate_timing(uint32_t peripheral_clock_rate, uint32_t target_bitrate, RHSHalCANTiming* out_timing);
