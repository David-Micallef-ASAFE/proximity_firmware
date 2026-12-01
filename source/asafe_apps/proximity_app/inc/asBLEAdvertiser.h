/* Copyright 2026 ASAFE Ltd. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 */

/**
 * \file    asBLEAdvertiser.h
 * \brief   Entry/Exit door advert sent by door anchors (see claude/specEntryExit.md §4.1).
 *          The advert format defines are also used by the tag scanner (asBLEScanner).
 */

#ifndef __AS_BLE_ADVERTISER_H_
#define __AS_BLE_ADVERTISER_H_

#include <stdint.h>
#include <stdbool.h>

#include "as_protocol.h"

/* Advert format (shared with asBLEScanner) */
#define DOOR_ADVERT_NAMESPACE_LEN 10
#define DOOR_ADVERT_INSTANCE_LEN 6
/* First 10 bytes of SHA-1("www.asafe.com/proximity") - differs from the manufacturing namespace */
#define DOOR_ADVERT_NAMESPACE {0x12, 0x1F, 0x7D, 0xDE, 0x12, 0x84, 0xE4, 0xDF, 0xF9, 0xC9}

/* Instance byte 0 - advert type */
#define DOOR_ADVERT_TYPE_RESERVED 0x00
#define DOOR_ADVERT_TYPE_ENTRY_EXIT 0x01
#define DOOR_ADVERT_TYPE_PROXIMITY 0x02

/* Eddystone-UID service data header: AD length, AD type, UUID 0xFEAA, frame type UID */
#define DOOR_ADVERT_SERVICE_HDR {0x15, 0x16, 0xAA, 0xFE, 0x00}
#define DOOR_ADVERT_SERVICE_HDR_LEN 5
/* Bytes between the start of AdvA and the service data header: AdvA (6) + Flags AD (3) + UUID list AD (4) */
#define DOOR_ADVERT_ADVA_TO_SERVICE 13

#ifdef AS_RTLS_ROLE_ANCHOR
/**
 * \brief   Loads the entry/exit settings and starts the task that keeps the advert in line with them.
 *          Call once the node is provisioned, before the stack is started.
 */
void asBLEAdvertiserInit(void);

/* Protocol handlers - key 28 doorAdvertEnabled */
asProtoStatus_e asBLEAdvertiserReadDoorAdvertEnabled(asProtoValue_t *value);
asProtoStatus_e asBLEAdvertiserWriteDoorAdvertEnabled(const asProtoValue_t *value);
#endif

#endif /* __AS_BLE_ADVERTISER_H_ */
