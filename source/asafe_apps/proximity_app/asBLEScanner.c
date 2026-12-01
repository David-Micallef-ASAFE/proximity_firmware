/* Copyright 2026 ASAFE Ltd. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 */

/**
 * \file    asBLEScanner.c
 * \brief   Entry/Exit on the tag (see claude/specEntryExit.md, TAG-xx requirements).
 *
 *          The tag keeps no entry/exit state. It only reports:
 *          - Proximity reports (endpoint 50): "I am near door anchor X", one episode per door visit
 *          - Entry/exit heartbeat (endpoint 51): "I am connected", with next hop and its RSSI
 *          The cloud works out entries, exits and doors from these two streams.
 *
 *          Flow (entryExitTask, 1 Hz):
 *            1. Connected state (route VALID + next hop heard within nextHopTimeout)
 *            2. Heartbeat on connect and every eeHeartbeatPeriod
 *            3. Proximity reports for the episode buffer (tracked, resent until confirmed)
 *            4. Start a 250 ms lib_beacon_rx window when scanning is needed
 *          scanWindowEndTask stops the scanner and runs the episode logic on the window results.
 */

#include <stdlib.h>
#include <string.h>

#include "api.h"
#include "node_configuration.h"
#include "app_scheduler.h"
#include "local_provisioning.h"
#include "stack_state.h"

#include "asBLEScanner.h"
#include "asBLEAdvertiser.h"
#include "as_proximity.h"
#include "as_storage.h"
#include "as_wirepas.h"
#include "as_types.h"

#define DEBUG_LOG_MODULE_NAME "BLE SCAN"
#define DEBUG_LOG_MAX_LEVEL LVL_INFO

#include "debug_log.h"

/* ------------------------------------------------------------------ */
/* Configuration (spec §5.2)                                           */
/* ------------------------------------------------------------------ */

#define PROX_SCAN_WINDOW_MS 250
#define PROX_SCAN_PERIOD_MS 1000
#define EE_BUFFER_SIZE 10
#define EE_TRACK_TIMEOUT_S 60
#define EE_HB_MIN_GAP_S 10
#define EE_WINDOW_MAX_DOORS 4 /* Distinct door anchors kept per scan window */

#define EE_MSG_VERSION 1
#define EE_REPORT_TYPE_DOOR_PROXIMITY 0x01

/* Report flags */
#define EE_REPORT_FLAG_CLOSED 0x01
#define EE_REPORT_FLAG_FIRST_SINCE_BOOT 0x02

/* Heartbeat flags */
#define EE_HB_FLAG_JUST_CONNECTED 0x01
#define EE_HB_FLAG_FIRST_SINCE_BOOT 0x02
#define EE_HB_FLAG_EPISODE_OPEN 0x04

/* Source endpoint - same choice as the status message (as_status.c) */
#if (ASAFE_DEVICE_TYPE == DEVICE_TYPE_KKM_K4W) || (ASAFE_DEVICE_TYPE == DEVICE_TYPE_KKM_C3W)
#define EE_ENDPOINT_SRC ASAFE_ENDPOINT_SRC_HR_TAG
#else
#define EE_ENDPOINT_SRC ASAFE_ENDPOINT_SRC_SR
#endif

/* ------------------------------------------------------------------ */
/* Settings (spec §5.1) - stored in AS_ENTRY_EXIT_RECORD_TAG            */
/* ------------------------------------------------------------------ */

#define SCANNER_SETTINGS_VERSION 1

typedef struct __attribute__((packed))
{
    uint8_t version;
    uint8_t entryExitEnabled;     /* key 19 */
    uint16_t eeHeartbeatPeriod;   /* key 20, s */
    uint8_t proxEnterRssi;        /* key 21, -dBm */
    uint8_t proxLeaveHysteresis;  /* key 22, dB */
    uint8_t proxLeaveWindows;     /* key 23 */
    uint16_t proxReportPeriod;    /* key 24, s */
    uint8_t nextHopTimeout;       /* key 25, s */
    uint8_t connChangeScanTime;   /* key 26, s, 0 = off */
    uint8_t fastReconnectEnabled; /* key 27 */
} asBLEScannerSettings_t;

static asBLEScannerSettings_t settings;

extern asProximitySettings_t asProximitySettings;

/* ------------------------------------------------------------------ */
/* Messages (spec §4.2, §4.3)                                          */
/* ------------------------------------------------------------------ */

typedef struct __attribute__((packed))
{
    uint8_t version;
    uint8_t type;
    uint8_t sequence;
    uint8_t episode;
    uint32_t door;
    uint16_t startAgeS;
    uint16_t lastAgeS;
    int8_t maxRssi;
    uint8_t flags;
} eeReportMsg_t; /* 14 bytes */

typedef struct __attribute__((packed))
{
    uint8_t version;
    uint8_t sequence;
    uint8_t flags;
    uint32_t nextHop;
    int8_t nextHopRssi;
    uint8_t routeCost;
    uint32_t openDoor;
} eeHeartbeatMsg_t; /* 13 bytes */

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

/* One slot per proximity episode (TAG-40) */
typedef struct
{
    bool used;
    bool open;
    bool unsent;   /* Changed while disconnected, not yet confirmed delivered */
    bool reported; /* At least one report built for this episode */
    bool inFlight;
    bool resend; /* Last report failed: resend with the same sequence */
    uint8_t episode;
    uint8_t sequence; /* Sequence of the last report built */
    uint16_t trackingId;
    uint32_t door;
    int8_t maxRssi;
    uint32_t startTs;
    uint32_t lastSeenTs;
    uint32_t lastReportTs;
    uint32_t sendTs;
    uint32_t sentLastSeenTs; /* lastSeenTs when the report in flight was built */
    bool sentOpen;           /* open when the report in flight was built */
} eeSlot_t;

static eeSlot_t slots[EE_BUFFER_SIZE];
static int8_t openSlot; /* Index of the open episode, -1 if none (TAG-34) */
static uint8_t outWindows;
static uint8_t nextEpisode;
static uint8_t nextReportSeq;
static uint16_t nextTrackingId;
static bool firstReportSent;

/* Heartbeat */
static uint8_t hbSequence;
static bool firstHbSent;
static uint32_t lastHbTs;
static uint32_t lastConnectHbTs;
static bool connectHbSent;

/* Connection */
static bool active;
static bool connected;
static asWirepasLinkInfo_t linkInfo;
static uint32_t connChangeScanUntilTs;

/* Scan window - filled from IRQ context by beaconReceivedCb */
typedef struct
{
    uint32_t door;
    int8_t rssi;
} eeHit_t;

static volatile eeHit_t windowHits[EE_WINDOW_MAX_DOORS];
static volatile uint8_t windowHitCount;
static volatile bool windowActive;
static volatile bool wirepasScanActive;
static volatile bool windowDisturbed; /* A Wirepas scan ran during the window (TAG-61) */

static const uint8_t doorNamespace[DOOR_ADVERT_NAMESPACE_LEN] = DOOR_ADVERT_NAMESPACE;
static const uint8_t doorServiceHdr[DOOR_ADVERT_SERVICE_HDR_LEN] = DOOR_ADVERT_SERVICE_HDR;

static uint32_t scanWindowEndTask(void);

/* ------------------------------------------------------------------ */
/* Settings                                                            */
/* ------------------------------------------------------------------ */

static void loadDefaults(void)
{
    settings.version = SCANNER_SETTINGS_VERSION;
    settings.entryExitEnabled = false;
    settings.eeHeartbeatPeriod = 60;
    settings.proxEnterRssi = 60;
    settings.proxLeaveHysteresis = 6;
    settings.proxLeaveWindows = 3;
    settings.proxReportPeriod = 30;
    settings.nextHopTimeout = 6;
    settings.connChangeScanTime = 15;
    settings.fastReconnectEnabled = true;
}

static void loadSettings(void)
{
    if (!asStorageReadEntryExitSettings(&settings, sizeof(settings)) ||
        settings.version != SCANNER_SETTINGS_VERSION)
    {
        LOG(LVL_INFO, "Loading default entry/exit settings");
        loadDefaults();
        asStorageWriteEntryExitSettings(&settings, sizeof(settings));
    }
    LOG(LVL_INFO, "Entry/Exit enabled %d, HB %u s, enter -%u dBm, hyst %u dB, leave %u, report %u s, nh %u s, cc %u s, fr %d",
        settings.entryExitEnabled, settings.eeHeartbeatPeriod, settings.proxEnterRssi, settings.proxLeaveHysteresis,
        settings.proxLeaveWindows, settings.proxReportPeriod, settings.nextHopTimeout, settings.connChangeScanTime,
        settings.fastReconnectEnabled);
}

static void saveSettings(void)
{
    asStorageWriteEntryExitSettings(&settings, sizeof(settings));
}

/* ------------------------------------------------------------------ */
/* BLE scanner                                                         */
/* ------------------------------------------------------------------ */

/*
 * IRQ context (TAG-22): only filter and copy.
 * The service data header is searched for rather than read at a fixed offset, so the parse does not
 * depend on whether the stack includes the PDU header in the payload. AdvA is at a fixed distance before it.
 */
static void beaconReceivedCb(const app_lib_beacon_rx_received_t *packet)
{
    const uint8_t *p = packet->payload;
    const uint8_t minLen = DOOR_ADVERT_ADVA_TO_SERVICE + DOOR_ADVERT_SERVICE_HDR_LEN + 1 +
                           DOOR_ADVERT_NAMESPACE_LEN + DOOR_ADVERT_INSTANCE_LEN;

    if (!windowActive || packet->length < minLen)
    {
        return;
    }

    for (uint8_t i = DOOR_ADVERT_ADVA_TO_SERVICE; i + minLen - DOOR_ADVERT_ADVA_TO_SERVICE <= packet->length; i++)
    {
        if (memcmp(&p[i], doorServiceHdr, DOOR_ADVERT_SERVICE_HDR_LEN) != 0)
        {
            continue;
        }
        const uint8_t *ns = &p[i + DOOR_ADVERT_SERVICE_HDR_LEN + 1]; /* skip ranging data */
        const uint8_t *instance = ns + DOOR_ADVERT_NAMESPACE_LEN;
        if (memcmp(ns, doorNamespace, DOOR_ADVERT_NAMESPACE_LEN) != 0 ||
            instance[0] != DOOR_ADVERT_TYPE_ENTRY_EXIT)
        {
            return;
        }

        /* AdvA: device type, mode, serial LSB first */
        const uint8_t *advA = &p[i - DOOR_ADVERT_ADVA_TO_SERVICE];
        uint32_t door = (uint32_t)advA[2] | ((uint32_t)advA[3] << 8) | ((uint32_t)advA[4] << 16) | ((uint32_t)advA[5] << 24);

        for (uint8_t h = 0; h < windowHitCount; h++)
        {
            if (windowHits[h].door == door)
            {
                if (packet->rssi > windowHits[h].rssi)
                {
                    windowHits[h].rssi = packet->rssi; /* TAG-30: strongest per window */
                }
                return;
            }
        }
        if (windowHitCount < EE_WINDOW_MAX_DOORS)
        {
            windowHits[windowHitCount].door = door;
            windowHits[windowHitCount].rssi = packet->rssi;
            windowHitCount++;
        }
        return;
    }
}

/* TAG-24: track Wirepas scans so that no BLE window starts during one */
static void stackEventCb(app_lib_stack_event_e event, void *param)
{
    (void)param;
    if (event == APP_LIB_STATE_STACK_EVENT_SCAN_STARTED)
    {
        wirepasScanActive = true;
        windowDisturbed = true;
    }
    else if (event == APP_LIB_STATE_STACK_EVENT_SCAN_STOPPED)
    {
        wirepasScanActive = false;
    }
}

static void startWindow(void)
{
    windowHitCount = 0;
    windowDisturbed = false;
    windowActive = true;
    if (lib_beacon_rx->startScanner(APP_LIB_BEACON_RX_CHANNEL_ALL) != APP_RES_OK)
    {
        windowActive = false;
        return;
    }
    App_Scheduler_addTask_execTime(scanWindowEndTask, PROX_SCAN_WINDOW_MS, 500);
}

static void stopWindow(void)
{
    if (lib_beacon_rx->isScannerStarted())
    {
        lib_beacon_rx->stopScanner();
    }
    windowActive = false;
}

/* ------------------------------------------------------------------ */
/* Episode buffer                                                      */
/* ------------------------------------------------------------------ */

static void markChanged(eeSlot_t *slot)
{
    // TAG-42: while disconnected every change has to reach the cloud on reconnection
    if (!connected)
    {
        slot->unsent = true;
    }
}

static int8_t allocSlot(void)
{
    int8_t oldestClosed = -1;

    for (int8_t i = 0; i < EE_BUFFER_SIZE; i++)
    {
        if (!slots[i].used)
        {
            return i;
        }
        if (!slots[i].open && (oldestClosed < 0 || slots[i].startTs < slots[oldestClosed].startTs))
        {
            oldestClosed = i;
        }
    }
    // TAG-48: buffer full, drop the oldest closed episode
    if (oldestClosed >= 0)
    {
        LOG(LVL_WARNING, "Episode buffer full, dropping episode %u", slots[oldestClosed].episode);
    }
    return oldestClosed;
}

static void freeDoneSlots(void)
{
    // TAG-47
    for (uint8_t i = 0; i < EE_BUFFER_SIZE; i++)
    {
        eeSlot_t *s = &slots[i];
        if (s->used && !s->open && !s->unsent && !s->inFlight && !s->resend)
        {
            s->used = false;
        }
    }
}

static void closeEpisode(uint32_t now)
{
    (void)now;
    if (openSlot < 0)
    {
        return;
    }
    eeSlot_t *s = &slots[openSlot];
    s->open = false;
    markChanged(s);
    LOG(LVL_INFO, "Episode %u closed (door %u)", s->episode, s->door);
    openSlot = -1;
    outWindows = 0;
}

static void startEpisode(uint32_t door, int8_t rssi, uint32_t now)
{
    int8_t idx = allocSlot();
    if (idx < 0)
    {
        LOG(LVL_ERROR, "No episode slot");
        return;
    }
    eeSlot_t *s = &slots[idx];
    memset(s, 0, sizeof(*s));
    s->used = true;
    s->open = true;
    s->episode = nextEpisode++;
    s->door = door;
    s->maxRssi = rssi;
    s->startTs = now;
    s->lastSeenTs = now;
    markChanged(s);
    openSlot = idx;
    outWindows = 0;
    LOG(LVL_INFO, "Episode %u started, door %u, %d dBm", s->episode, door, rssi);

    // TAG-60: get a connection as soon as possible so the cloud hears about the door
    if (!connected && settings.fastReconnectEnabled && !wirepasScanActive)
    {
        lib_state->startScanNbors();
    }
}

/* Episode logic on the results of one scan window (TAG-30..34) */
static void processWindow(uint32_t now)
{
    eeHit_t hits[EE_WINDOW_MAX_DOORS];
    uint8_t count;
    bool disturbed;
    int16_t enterThr = -(int16_t)settings.proxEnterRssi;
    int16_t leaveThr = enterThr - (int16_t)settings.proxLeaveHysteresis;
    int8_t best = -1;

    Sys_enterCriticalSection();
    count = windowHitCount;
    for (uint8_t i = 0; i < count; i++)
    {
        hits[i].door = windowHits[i].door;
        hits[i].rssi = windowHits[i].rssi;
    }
    disturbed = windowDisturbed;
    Sys_exitCriticalSection();

    // Strongest door at or above the enter threshold
    for (uint8_t i = 0; i < count; i++)
    {
        if (hits[i].rssi >= enterThr && (best < 0 || hits[i].rssi > hits[best].rssi))
        {
            best = i;
        }
    }

    if (openSlot >= 0)
    {
        eeSlot_t *s = &slots[openSlot];
        bool in = false;

        for (uint8_t i = 0; i < count; i++)
        {
            if (hits[i].door == s->door && hits[i].rssi >= leaveThr)
            {
                in = true;
                s->lastSeenTs = now;
                if (hits[i].rssi > s->maxRssi)
                {
                    s->maxRssi = hits[i].rssi;
                }
                markChanged(s);
            }
        }

        if (best >= 0 && hits[best].door != s->door)
        {
            // TAG-34: a different door ends this episode and starts a new one
            closeEpisode(now);
            startEpisode(hits[best].door, hits[best].rssi, now);
        }
        else if (in)
        {
            outWindows = 0;
        }
        else if (!disturbed)
        {
            // TAG-33 / TAG-61: a window cut by a Wirepas scan does not count as "out"
            if (++outWindows >= settings.proxLeaveWindows)
            {
                closeEpisode(now);
            }
        }
    }
    else if (best >= 0)
    {
        startEpisode(hits[best].door, hits[best].rssi, now);
    }
}

/* ------------------------------------------------------------------ */
/* Sending                                                             */
/* ------------------------------------------------------------------ */

static uint16_t ageS(uint32_t now, uint32_t ts)
{
    uint32_t age = now - ts;
    return (age > UINT16_MAX) ? UINT16_MAX : (uint16_t)age;
}

static void reportSentCb(const app_lib_data_sent_status_t *status)
{
    for (uint8_t i = 0; i < EE_BUFFER_SIZE; i++)
    {
        eeSlot_t *s = &slots[i];
        if (!s->used || !s->inFlight || s->trackingId != status->tracking_id)
        {
            continue;
        }
        s->inFlight = false;
        if (status->success)
        {
            s->resend = false;
            // TAG-45: only confirmed if nothing changed while the report was in flight
            if (s->lastSeenTs == s->sentLastSeenTs && s->open == s->sentOpen)
            {
                s->unsent = false;
            }
        }
        else
        {
            s->resend = true; // TAG-46
        }
        return;
    }
}

static void sendReport(eeSlot_t *s, uint32_t now)
{
    eeReportMsg_t msg;

    if (!s->resend)
    {
        s->sequence = nextReportSeq++;
    }

    msg.version = EE_MSG_VERSION;
    msg.type = EE_REPORT_TYPE_DOOR_PROXIMITY;
    msg.sequence = s->sequence;
    msg.episode = s->episode;
    msg.door = s->door;
    msg.startAgeS = ageS(now, s->startTs); // TAG-49: ages at build time
    msg.lastAgeS = ageS(now, s->lastSeenTs);
    msg.maxRssi = s->maxRssi;
    msg.flags = (s->open ? 0 : EE_REPORT_FLAG_CLOSED) | (firstReportSent ? 0 : EE_REPORT_FLAG_FIRST_SINCE_BOOT);

    s->trackingId = nextTrackingId++;
    if (nextTrackingId == APP_LIB_DATA_NO_TRACKING_ID)
    {
        nextTrackingId = 0;
    }
    s->sentLastSeenTs = s->lastSeenTs;
    s->sentOpen = s->open;
    s->sendTs = now;
    s->lastReportTs = now;
    s->reported = true;

    if (asWirepasSendTracked((uint8_t *)&msg, sizeof(msg), EE_ENDPOINT_SRC, ASAFE_ENDPOINT_ENTRY_EXIT_REPORT_DST,
                             s->trackingId, reportSentCb) == APP_LIB_DATA_SEND_RES_SUCCESS)
    {
        s->inFlight = true;
        s->resend = false;
        firstReportSent = true;
        LOG(LVL_INFO, "Report seq %u episode %u door %u", msg.sequence, msg.episode, msg.door);
    }
    else
    {
        s->resend = true;
    }
}

static bool reportDue(eeSlot_t *s, uint32_t now)
{
    if (!s->used)
    {
        return false;
    }
    if (s->inFlight)
    {
        if (now - s->sendTs < EE_TRACK_TIMEOUT_S)
        {
            return false;
        }
        // TAG-46: no tracking result in time, send again
        s->inFlight = false;
        s->resend = true;
    }
    return s->resend || s->unsent || !s->reported ||
           (s->open && (now - s->lastReportTs) >= settings.proxReportPeriod); // TAG-41
}

/* TAG-43: oldest episode first */
static void sendDueReports(uint32_t now)
{
    bool done[EE_BUFFER_SIZE] = {false};

    for (uint8_t n = 0; n < EE_BUFFER_SIZE; n++)
    {
        int8_t oldest = -1;
        for (uint8_t i = 0; i < EE_BUFFER_SIZE; i++)
        {
            if (!done[i] && reportDue(&slots[i], now) &&
                (oldest < 0 || slots[i].startTs < slots[oldest].startTs))
            {
                oldest = i;
            }
        }
        if (oldest < 0)
        {
            return;
        }
        done[oldest] = true;
        sendReport(&slots[oldest], now);
    }
}

static void sendHeartbeat(uint32_t now, bool justConnected)
{
    eeHeartbeatMsg_t msg;

    msg.version = EE_MSG_VERSION;
    msg.sequence = hbSequence++;
    msg.flags = (justConnected ? EE_HB_FLAG_JUST_CONNECTED : 0) |
                (firstHbSent ? 0 : EE_HB_FLAG_FIRST_SINCE_BOOT) |
                (openSlot >= 0 ? EE_HB_FLAG_EPISODE_OPEN : 0);
    msg.nextHop = linkInfo.nextHop;
    msg.nextHopRssi = linkInfo.nextHopRssi;
    msg.routeCost = linkInfo.cost;
    msg.openDoor = (openSlot >= 0) ? slots[openSlot].door : 0;

    // TAG-53: not tracked, a missed heartbeat is information for the cloud
    asWirepasSend((uint8_t *)&msg, sizeof(msg), EE_ENDPOINT_SRC, ASAFE_ENDPOINT_ENTRY_EXIT_HEARTBEAT_DST, APP_LIB_DATA_QOS_NORMAL);
    firstHbSent = true;
    lastHbTs = now;
    LOG(LVL_INFO, "Heartbeat seq %u nh %u rssi %d%s", msg.sequence, msg.nextHop, msg.nextHopRssi, justConnected ? " (connect)" : "");
}

/* ------------------------------------------------------------------ */
/* Tasks                                                               */
/* ------------------------------------------------------------------ */

static void resetState(void)
{
    stopWindow();
    App_Scheduler_cancelTask(scanWindowEndTask);
    memset(slots, 0, sizeof(slots));
    openSlot = -1;
    outWindows = 0;
    connected = false;
    connChangeScanUntilTs = 0;
}

/* TAG-01 */
static bool entryExitWanted(void)
{
    return settings.entryExitEnabled &&
           Local_provisioning_is_provisioned() &&
           asProximitySettings.mode == AS_MODE_RUN &&
           lib_state->getStackState() == APP_LIB_STATE_STARTED;
}

static uint32_t scanWindowEndTask(void)
{
    if (windowActive)
    {
        stopWindow();
        processWindow(lib_time->getTimestampS());
    }
    return APP_SCHEDULER_STOP_TASK;
}

static uint32_t entryExitTask(void)
{
    uint32_t now = lib_time->getTimestampS();
    bool wasConnected;

    if (!entryExitWanted())
    {
        if (active)
        {
            LOG(LVL_INFO, "Entry/Exit inactive");
            resetState();
            active = false;
        }
        return PROX_SCAN_PERIOD_MS;
    }
    if (!active)
    {
        LOG(LVL_INFO, "Entry/Exit active");
        resetState();
        active = true;
    }
    wasConnected = connected;

    /* 1. Connected state (TAG-10..12) */
    connected = asWirepasIsConnected(settings.nextHopTimeout, &linkInfo);
    if (connected != wasConnected)
    {
        LOG(LVL_INFO, "%s", connected ? "Connected" : "Disconnected");
        connChangeScanUntilTs = now + settings.connChangeScanTime; // TAG-23
    }

    /* 2. Heartbeat (TAG-50, TAG-51) */
    if (connected)
    {
        if (!wasConnected && (!connectHbSent || (now - lastConnectHbTs) >= EE_HB_MIN_GAP_S))
        {
            sendHeartbeat(now, true);
            lastConnectHbTs = now;
            connectHbSent = true;
        }
        else if ((now - lastHbTs) >= settings.eeHeartbeatPeriod)
        {
            sendHeartbeat(now, false);
        }

        /* 3. Reports, after the heartbeat (TAG-43) */
        sendDueReports(now);
    }
    freeDoneSlots();

    /* 4. Scan window (TAG-20, TAG-21, TAG-24) */
    bool scanNeeded = asProximityIsDeviceInMotion() || openSlot >= 0 || now < connChangeScanUntilTs;
    if (scanNeeded && !windowActive && !wirepasScanActive)
    {
        startWindow();
    }

    return PROX_SCAN_PERIOD_MS;
}

/* ------------------------------------------------------------------ */
/* Public                                                              */
/* ------------------------------------------------------------------ */

void asBLEScannerInit(void)
{
    loadSettings();

    openSlot = -1;
    active = false;
    windowActive = false;
    wirepasScanActive = false;

    lib_beacon_rx->setBeaconReceivedCb(beaconReceivedCb);
    Stack_State_addEventCb(stackEventCb,
                           (1 << APP_LIB_STATE_STACK_EVENT_SCAN_STARTED) | (1 << APP_LIB_STATE_STACK_EVENT_SCAN_STOPPED));

    App_Scheduler_addTask_execTime(entryExitTask, PROX_SCAN_PERIOD_MS, 1000);
}

/* ------------------------------------------------------------------ */
/* Protocol handlers (keys 19..27). Range checks are done by the       */
/* protocol engine from the key table.                                 */
/* ------------------------------------------------------------------ */

#define SCANNER_UINT_HANDLERS(name, field)                               \
    asProtoStatus_e asBLEScannerRead##name(asProtoValue_t *value)        \
    {                                                                    \
        value->u32 = settings.field;                                     \
        return AS_PROTO_STATUS_OK;                                       \
    }                                                                    \
    asProtoStatus_e asBLEScannerWrite##name(const asProtoValue_t *value) \
    {                                                                    \
        LOG(LVL_INFO, "WRITE " #field ": %u", (unsigned int)value->u32); \
        settings.field = value->u32;                                     \
        saveSettings();                                                  \
        return AS_PROTO_STATUS_OK;                                       \
    }

#define SCANNER_BOOL_HANDLERS(name, field)                               \
    asProtoStatus_e asBLEScannerRead##name(asProtoValue_t *value)        \
    {                                                                    \
        value->boolean = settings.field;                                 \
        return AS_PROTO_STATUS_OK;                                       \
    }                                                                    \
    asProtoStatus_e asBLEScannerWrite##name(const asProtoValue_t *value) \
    {                                                                    \
        LOG(LVL_INFO, "WRITE " #field ": %d", value->boolean);           \
        settings.field = value->boolean;                                 \
        saveSettings();                                                  \
        return AS_PROTO_STATUS_OK;                                       \
    }

/* TAG-02: entryExitTask picks up the change on its next run, no reset needed */
SCANNER_BOOL_HANDLERS(EntryExitEnabled, entryExitEnabled)
SCANNER_UINT_HANDLERS(HeartbeatPeriod, eeHeartbeatPeriod)
SCANNER_UINT_HANDLERS(EnterRssi, proxEnterRssi)
SCANNER_UINT_HANDLERS(LeaveHysteresis, proxLeaveHysteresis)
SCANNER_UINT_HANDLERS(LeaveWindows, proxLeaveWindows)
SCANNER_UINT_HANDLERS(ReportPeriod, proxReportPeriod)
SCANNER_UINT_HANDLERS(NextHopTimeout, nextHopTimeout)
SCANNER_UINT_HANDLERS(ConnChangeScanTime, connChangeScanTime)
SCANNER_BOOL_HANDLERS(FastReconnectEnabled, fastReconnectEnabled)
