/* Copyright 2026 ASAFE Ltd. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 */

/**
 * \file    asBLEScanner.h
 * \brief   Entry/Exit on the tag: door scanning, proximity reports and entry/exit heartbeat
 *          (see claude/specEntryExit.md).
 */

#ifndef __AS_BLE_SCANNER_H_
#define __AS_BLE_SCANNER_H_

#include <stdint.h>
#include <stdbool.h>

#include "as_protocol.h"

#ifdef AS_RTLS_ROLE_TAG
/**
 * \brief   Loads the entry/exit settings and starts the entry/exit task.
 *          Call once the node is provisioned, before the stack is started.
 */
void asBLEScannerInit(void);

/* Protocol handlers - keys 19..27 */
#define AS_BLE_SCANNER_HANDLERS(name)                                 \
    asProtoStatus_e asBLEScannerRead##name(asProtoValue_t *value); \
    asProtoStatus_e asBLEScannerWrite##name(const asProtoValue_t *value);

AS_BLE_SCANNER_HANDLERS(EntryExitEnabled)     /* 19 */
AS_BLE_SCANNER_HANDLERS(HeartbeatPeriod)      /* 20 */
AS_BLE_SCANNER_HANDLERS(EnterRssi)            /* 21 */
AS_BLE_SCANNER_HANDLERS(LeaveHysteresis)      /* 22 */
AS_BLE_SCANNER_HANDLERS(LeaveWindows)         /* 23 */
AS_BLE_SCANNER_HANDLERS(ReportPeriod)         /* 24 */
AS_BLE_SCANNER_HANDLERS(NextHopTimeout)       /* 25 */
AS_BLE_SCANNER_HANDLERS(ConnChangeScanTime)   /* 26 */
AS_BLE_SCANNER_HANDLERS(FastReconnectEnabled) /* 27 */
#endif

#endif /* __AS_BLE_SCANNER_H_ */
