/* Copyright 2026 ASAFE Ltd. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 */

/**
 * \file    asBLEAdvertiser.c
 * \brief   Entry/Exit door advert (anchor only). See claude/specEntryExit.md, ANC-01..07.
 *
 *          A door anchor sends an Eddystone-UID advert with lib_beacon_tx while the Wirepas stack runs:
 *          - AdvA: same layout as the bare-metal beacon (device type, mode, serial LSB first)
 *          - Namespace: SHA-1("www.asafe.com/proximity")[0..9]
 *          - Instance byte 0: DOOR_ADVERT_TYPE_ENTRY_EXIT, bytes 1..5 reserved
 *
 *          A periodic task compares the wanted state (setting, provisioned, RUN mode, stack running)
 *          with the actual state, so changes to the setting apply without a reset.
 */

#include <stdlib.h>
#include <string.h>

#include "api.h"
#include "node_configuration.h"
#include "app_scheduler.h"
#include "local_provisioning.h"

#include "asBLEAdvertiser.h"
#include "as_proximity.h"
#include "as_storage.h"
#include "as_types.h"

#define DEBUG_LOG_MODULE_NAME "BLE ADV"
#define DEBUG_LOG_MAX_LEVEL LVL_INFO

#include "debug_log.h"

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */

#define DOOR_ADVERT_INTERVAL_MS 123   /* ~8.1 Hz, >= APP_LIB_BEACON_TX_MIN_INTERVAL */
#define DOOR_ADVERT_TX_POWER_DBM 0    /* Requested TX power */
#define DOOR_ADVERT_TX_AT_0M (-20)    /* Eddystone ranging data for 0 dBm, as the bare-metal beacon */
#define DOOR_ADVERT_TASK_PERIOD_MS 1000

#define DOOR_ADVERT_BEACON_IDX 0

#define ADVERTISER_SETTINGS_VERSION 1

/* Stored in the entry/exit settings record (AS_ENTRY_EXIT_RECORD_TAG) */
typedef struct __attribute__((packed))
{
    uint8_t version;
    uint8_t doorAdvertEnabled;
} asBLEAdvertiserSettings_t;

extern asProximitySettings_t asProximitySettings;

static asBLEAdvertiserSettings_t settings;
static bool advertActive;

/* PDU header + AdvA (6) + AdvData (29) = 36 bytes, <= APP_LIB_BEACON_TX_MAX_NUM_BYTES */
static uint8_t advert[36];

/* ------------------------------------------------------------------ */
/* Settings                                                            */
/* ------------------------------------------------------------------ */

static void loadSettings(void)
{
    if (!asStorageReadEntryExitSettings(&settings, sizeof(settings)) ||
        settings.version != ADVERTISER_SETTINGS_VERSION)
    {
        LOG(LVL_INFO, "Loading default door advert settings");
        settings.version = ADVERTISER_SETTINGS_VERSION;
        settings.doorAdvertEnabled = false;
        asStorageWriteEntryExitSettings(&settings, sizeof(settings));
    }
    LOG(LVL_INFO, "Door advert enabled: %d", settings.doorAdvertEnabled);
}

/* ------------------------------------------------------------------ */
/* Advert                                                              */
/* ------------------------------------------------------------------ */

static uint8_t buildAdvert(void)
{
    static const uint8_t ns[DOOR_ADVERT_NAMESPACE_LEN] = DOOR_ADVERT_NAMESPACE;
    static const uint8_t serviceHdr[DOOR_ADVERT_SERVICE_HDR_LEN] = DOOR_ADVERT_SERVICE_HDR;
    uint32_t serial = getUniqueAddress();
    uint8_t *p = advert;

    *p++ = 0x42; /* ADV_NONCONN_IND, random address. The stack inserts the length byte. */

    /* AdvA - same layout as the bare-metal beacon (bleBareMetalBeacon.md §3.4) */
    *p++ = (uint8_t)ASAFE_DEVICE_TYPE;
    *p++ = (uint8_t)asProximitySettings.mode;
    *p++ = (uint8_t)(serial);
    *p++ = (uint8_t)(serial >> 8);
    *p++ = (uint8_t)(serial >> 16);
    *p++ = (uint8_t)(serial >> 24);

    /* AD: Flags - BR/EDR not supported */
    *p++ = 0x02;
    *p++ = 0x01;
    *p++ = 0x04;

    /* AD: Complete list of 16-bit UUIDs - Eddystone */
    *p++ = 0x03;
    *p++ = 0x03;
    *p++ = 0xAA;
    *p++ = 0xFE;

    /* AD: Service data - Eddystone-UID */
    memcpy(p, serviceHdr, sizeof(serviceHdr));
    p += sizeof(serviceHdr);
    *p++ = (uint8_t)(int8_t)DOOR_ADVERT_TX_AT_0M;
    memcpy(p, ns, sizeof(ns));
    p += sizeof(ns);

    /* Instance */
    *p++ = DOOR_ADVERT_TYPE_ENTRY_EXIT;
    memset(p, 0, DOOR_ADVERT_INSTANCE_LEN - 1);
    p += DOOR_ADVERT_INSTANCE_LEN - 1;

    return (uint8_t)(p - advert);
}

static bool startAdvert(void)
{
    int8_t power = DOOR_ADVERT_TX_POWER_DBM;
    uint8_t len = buildAdvert();

    lib_beacon_tx->clearBeacons();
    if (lib_beacon_tx->setBeaconInterval(DOOR_ADVERT_INTERVAL_MS) != APP_RES_OK ||
        lib_beacon_tx->setBeaconPower(DOOR_ADVERT_BEACON_IDX, &power) != APP_RES_OK ||
        lib_beacon_tx->setBeaconChannels(DOOR_ADVERT_BEACON_IDX, APP_LIB_BEACON_TX_CHANNELS_ALL) != APP_RES_OK ||
        lib_beacon_tx->setBeaconContents(DOOR_ADVERT_BEACON_IDX, advert, len) != APP_RES_OK ||
        lib_beacon_tx->enableBeacons(true) != APP_RES_OK)
    {
        LOG(LVL_ERROR, "Door advert start failed");
        return false;
    }
    LOG(LVL_INFO, "Door advert started, %d ms, %d dBm", DOOR_ADVERT_INTERVAL_MS, power);
    return true;
}

static void stopAdvert(void)
{
    lib_beacon_tx->enableBeacons(false);
    LOG(LVL_INFO, "Door advert stopped");
}

/* ANC-01, ANC-05: advertise only when enabled, provisioned, in RUN mode and with the stack running.
   The bare-metal manufacturing beacon needs the stack stopped, so it can never overlap (ANC-06). */
static bool advertWanted(void)
{
    return settings.doorAdvertEnabled &&
           Local_provisioning_is_provisioned() &&
           asProximitySettings.mode == AS_MODE_RUN &&
           lib_state->getStackState() == APP_LIB_STATE_STARTED;
}

static uint32_t advertiserTask(void)
{
    bool wanted = advertWanted();

    if (wanted && !advertActive)
    {
        // Retried on the next run if it fails (e.g. stack still starting)
        advertActive = startAdvert();
    }
    else if (!wanted && advertActive)
    {
        stopAdvert();
        advertActive = false;
    }
    return DOOR_ADVERT_TASK_PERIOD_MS;
}

/* ------------------------------------------------------------------ */
/* Public                                                              */
/* ------------------------------------------------------------------ */

void asBLEAdvertiserInit(void)
{
    loadSettings();
    advertActive = false;
    App_Scheduler_addTask_execTime(advertiserTask, DOOR_ADVERT_TASK_PERIOD_MS, 500);
}

/* Key 28 - doorAdvertEnabled (R/W, Bool) */
asProtoStatus_e asBLEAdvertiserReadDoorAdvertEnabled(asProtoValue_t *value)
{
    value->boolean = settings.doorAdvertEnabled;
    return AS_PROTO_STATUS_OK;
}

asProtoStatus_e asBLEAdvertiserWriteDoorAdvertEnabled(const asProtoValue_t *value)
{
    LOG(LVL_INFO, "WRITE Door Advert Enabled: %d", value->boolean);
    settings.doorAdvertEnabled = value->boolean;
    asStorageWriteEntryExitSettings(&settings, sizeof(settings));
    // ANC-04: applied by advertiserTask without a reset
    App_Scheduler_addTask_execTime(advertiserTask, APP_SCHEDULER_SCHEDULE_ASAP, 500);
    return AS_PROTO_STATUS_OK;
}
