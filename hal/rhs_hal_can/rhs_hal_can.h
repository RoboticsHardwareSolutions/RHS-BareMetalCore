#pragma once
#include "stdint.h"
#include "stdbool.h"

typedef enum
{
    FrameTypeNO,
    FrameTypeStdID,
    FrameTypeExtID,
} FrameType;

typedef struct
{
    uint32_t  id;
    uint8_t   len;
    FrameType type;
    bool      rtr;
    uint8_t   payload[8];
} RHSHalCANFrameType;

typedef struct
{
    uint32_t tx_msgs;
    uint32_t tx_errs;
    uint32_t tx_ovfs;
    uint32_t rx_msgs;
    uint32_t rx_errs;
    uint32_t rx_ovfs;
} RHSHalCANStatistic;

typedef enum
{
    RHSHalCANId1,
#if !defined(BMPLC_XL) && !defined(BMPLC_M) && !defined(STM32G0B1xx)
    RHSHalCANId2,
#endif
    RHSHalCANIdMax,
} RHSHalCANId;

typedef enum
{
    RHSHalCANSCEEventTXPassive = (1 << 0),
    RHSHalCANSCEEventRXPassive = (1 << 1),
    RHSHalCANSCEEventBusOff    = (1 << 2),
    RHSHalCANSCEEventError     = (1 << 3),
} RHSHalCANSCEEvent;

/** Called from interrupt context -- the handler must be thread-safe on its own side. */
typedef void (*RHSHalCANAsyncSCECallback)(RHSHalCANId id, RHSHalCANSCEEvent event, void* context);
typedef void (*RHSHalCANAsyncTxCallback)(void* context);
typedef void (*RHSHalCANAsyncRxCallback)(RHSHalCANId id, void* context);

void* rhs_hal_can_get_handle(RHSHalCANId id);

/** Starts the peripheral. After bus-off it recovers by itself (bxCAN ABOM, FDCAN CCCR.INIT cleared in the ISR)
 * once the bus is idle for 128 x 11 recessive bits; RHSHalCANSCEEventBusOff is reported to the SCE callback.
 * Returns false (does not crash) if no valid bit-timing exists for `baud` on this peripheral's clock. */
bool rhs_hal_can_init(RHSHalCANId id, uint32_t baud);

void rhs_hal_can_deinit(RHSHalCANId id);

void rhs_hal_can_async_sce(RHSHalCANId id, RHSHalCANAsyncSCECallback callback, void* context);

bool rhs_hal_can_tx(RHSHalCANId id, RHSHalCANFrameType* frame);

void rhs_hal_can_tx_cmplt_cb(RHSHalCANId id, RHSHalCANAsyncTxCallback callback, void* context);

void rhs_hal_can_async_rx_start(RHSHalCANId id, RHSHalCANAsyncRxCallback callback, void* context);

bool rhs_hal_can_rx(RHSHalCANId id, RHSHalCANFrameType* frame);

RHSHalCANStatistic rhs_hal_can_get_statistic(RHSHalCANId id);
