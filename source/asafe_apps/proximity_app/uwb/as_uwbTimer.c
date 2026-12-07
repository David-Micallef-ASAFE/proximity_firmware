/* Copyright 2022 Redlore. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 *
 */

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "api.h"
#include "node_configuration.h"
#include "app_scheduler.h"

#include "as_uwbTimer.h"
#include "board.h"

#include "as_uwb.h"
#include "as_spi.h"
#include "as_proximity.h"

#include "as_ranging.h"

#include "random.h"

#include "as_nbor.h"
#include "as_wirepas.h"
#include "local_provisioning.h"
#include "as_storage.h"

#define MOTION_RESCAN_SECONDS 8
#define DISCOVERY_ATTEMPT_THRESHOLD 2
#define DISCOVERY_RESCAN_BACKOFF_SECONDS 5

#define POST_MOTION_FAST_RATE_SECONDS 30
#define POST_MOTION_FAST_RATE_SCANS 10

// This will be moved to flash
#ifndef BEACON_TRANSMIT_TICK
#define BEACON_TRANSMIT_TICK 8
#endif

/*----------------DEBUG-------------------------------------------*/
#define DEBUG_LOG_MODULE_NAME "TIMER"
#define DEBUG_LOG_MAX_LEVEL LVL_INFO
#include "debug_log.h"
/*----------------DEBUG-------------------------------------------*/

#define DISCOVERY_CYCLE_TIME_SEC 600

typedef enum
{
    TAG_STATE_DISCOVERY,
    TAG_STATE_RANGING,
    TAG_STATE_IDLE
} tagState_e;

tagState_e tagState;

typedef enum
{
    TAG_CONDITION_STATIONARY,
    TAG_CONDITION_MOTION,
    TAG_CONDITION_OFFLINE
} tagCondition_e;

// /*States for the DW1000*/
typedef enum
{
    DW1000_STATE_SLEEP,
    DW1000_STATE_IDLE,
    DW1000_STATE_WAKEUP_ST1,
    DW1000_STATE_WAKEUP_ST2,
    DW1000_STATE_NBOR_DISCOVERY_ST1,
    DW1000_STATE_NBOR_DISCOVERY_ST2,
    DW1000_STATE_RANGING_ST1,
    DW1000_STATE_RANGING_ST2,

    DW1000_STATE_TX_DISCOVERY,
    DW1000_STATE_RANGING_TX_RSS,
    DW1000_STATE_RANGING_TX_RSE,
    DW1000_STATE_RANGING_SCHEDULE_PLANNING,
    DW1000_STATE_TX_NBOR_RST,

    DW1000_STATE_SELECT_TASK,

    DW1000_STATE_DISCOVER_NBORS,
    DW1000_STATE_WAIT_DONE,

} dw1000State_e;

// Used for Motion
tagCondition_e tagCondition;
// extern uwbTiming_t uwbTiming;    // Defined in uwb.c

#define UWB_CYCLE 5000 // mS
#define UWB_CYCLE_S (UWB_CYCLE / 1000)

#define UWB_SLOT_SIZE 50                      // mS
#define UWB_SLOT_TICKS (TIMER_100MS_TICK / 2) // 50Ms
#define UWB_SLOT_PADDING_RANGING 5            // mS
#define UWB_SLOTS_AVAILABLE (UWB_CYCLE / UWB_SLOT_SIZE)

#define LAST_SCAN_TIME_THRESHOLD 10 // Seconds

#define UWB_CYCLE_TICKS (UWB_SLOT_TICKS * UWB_SLOTS_AVAILABLE)

bool uwbSafeSleepActivated;

bool uwbCollisionDetected;

uint32_t currentSlotStartTimestampHp; // Indicates when the running operation started

// Note that we will not 'schedule' TX_DISCOVERY as these are always every 250mS
#define SLOTS_NUM_TX_DISCOVERY 5
#define SLOTS_NUM_TOTAL 200 // 10000/50

uint8_t currentSlotIdx;
uint8_t rangingSlotIdx;

uint32_t lastRangingScan;
uint32_t lastDiscoveryScan;


extern asProximitySettings_t asProximitySettings;

bool requestMotionScan;
bool requestStationaryScan;

static void timerAssignRangingSlot();

#ifdef AS_RTLS_ROLE_TAG
/* UWB settings - stored in AS_UWB_RECORD_TAG */
#define UWB_SETTINGS_VERSION 2
#define UWB_SETTINGS_V1_SIZE 2 /* version + servingAnchorHopping */

#define STATIONARY_ATTEMPTS_DEFAULT 3
#define STATIONARY_ATTEMPTS_MAX 10
#define GOOD_SCAN_MIN_ANCHORS_DEFAULT 3
#define GOOD_SCAN_MIN_LOS_DEFAULT 65 /* Below 65 = NLOS band, see claude/uwb-los-quality.md */
#define STATIONARY_RETRY_PERIOD_DEFAULT_S 60

/* An attempt that waits this long for its preferred serving anchor accepts any other anchor (~2.5 anchor cycles) */
#define STATIONARY_ATTEMPT_WAIT_S 25

typedef struct __attribute__((packed))
{
    uint8_t version;
    uint8_t servingAnchorHopping;   /* key 29 */
    uint8_t stationaryAttempts;     /* key 30: max ranging attempts per stationary session */
    uint8_t goodScanMinAnchors;     /* key 31: neighbour anchors (with acceptable LOS) for a good scan */
    uint8_t goodScanMinLos;         /* key 32: losQuality threshold, 0 = LOS not checked */
    uint16_t stationaryRetryPeriod; /* key 33: seconds before retrying a failed session, 0 = off */
} asUWBTimerSettings_t;

static asUWBTimerSettings_t uwbSettings;

static void timerSettingsDefaults(bool keepHopping)
{
    uint8_t hopping = keepHopping ? uwbSettings.servingAnchorHopping : false;
    uwbSettings.version = UWB_SETTINGS_VERSION;
    uwbSettings.servingAnchorHopping = hopping;
    uwbSettings.stationaryAttempts = STATIONARY_ATTEMPTS_DEFAULT;
    uwbSettings.goodScanMinAnchors = GOOD_SCAN_MIN_ANCHORS_DEFAULT;
    uwbSettings.goodScanMinLos = GOOD_SCAN_MIN_LOS_DEFAULT;
    uwbSettings.stationaryRetryPeriod = STATIONARY_RETRY_PERIOD_DEFAULT_S;
}

static void timerLoadSettings(void)
{
    if (asStorageReadUwbSettings(&uwbSettings, sizeof(uwbSettings)) && uwbSettings.version == UWB_SETTINGS_VERSION)
    {
        // Current record
    }
    else if (asStorageReadUwbSettings(&uwbSettings, UWB_SETTINGS_V1_SIZE) && uwbSettings.version == 1)
    {
        LOG(LVL_INFO, "Migrating UWB settings v1");
        timerSettingsDefaults(true);
        asStorageWriteUwbSettings(&uwbSettings, sizeof(uwbSettings));
    }
    else
    {
        LOG(LVL_INFO, "Loading default UWB settings");
        timerSettingsDefaults(false);
        asStorageWriteUwbSettings(&uwbSettings, sizeof(uwbSettings));
    }
    LOG(LVL_INFO, "UWB Hop %d Att %d MinA %d MinLOS %d Retry %d", uwbSettings.servingAnchorHopping, uwbSettings.stationaryAttempts,
        uwbSettings.goodScanMinAnchors, uwbSettings.goodScanMinLos, uwbSettings.stationaryRetryPeriod);
}

/*
 * Stationary sessions
 * -------------------
 * While moving, a bad scan cannot be repeated because the tag has already moved on. Once the tag is still,
 * it can: every stationary request (end of motion, or the periodic stationary update) starts a session.
 *
 *  - An attempt only starts while the tag is not in motion, so the first stationary scan after motion
 *    is taken once the tag has settled.
 *  - After each attempt the slot is evaluated (rangingEvaluate). A good scan has RSS and RSE from the
 *    serving anchor, an acceptable serving link LOS, and at least goodScanMinAnchors neighbours with
 *    acceptable LOS. A good scan ends the session.
 *  - Otherwise another attempt is made, up to stationaryAttempts, each with a serving anchor not yet used
 *    in this session (different geometry and different links). Every attempt is reported, so the cloud
 *    can fuse all of them for the same stationary position.
 *  - If no attempt was good, a new session is scheduled after stationaryRetryPeriod, doubling after every
 *    failed session, capped at the stationary update period. Motion cancels the session and the backoff.
 */
typedef enum
{
    STATIONARY_SESSION_IDLE,
    STATIONARY_SESSION_ACTIVE,
    STATIONARY_SESSION_BACKOFF,
} stationarySessionState_e;

static struct
{
    stationarySessionState_e state;
    uint8_t attempts;                        // Attempts completed in this session
    uint32_t tried[STATIONARY_ATTEMPTS_MAX]; // Serving anchors used in this session
    uint32_t waitStart;                      // When the current attempt started waiting for a serving anchor
    uint32_t retryAt;                        // BACKOFF: when the next session starts
    uint32_t backoffS;                       // Delay before the next session if this one fails
    bool attemptInProgress;                  // A stationary ranging of this session is running
} stationarySession;

static bool stationaryAnchorTried(uint32_t address)
{
    uint8_t idx;
    for (idx = 0; idx < stationarySession.attempts && idx < STATIONARY_ATTEMPTS_MAX; idx++)
    {
        if (stationarySession.tried[idx] == address)
        {
            return true;
        }
    }
    return false;
}

/* Retry candidates, best first: unused and able to bring enough neighbours, unused, anything */
static bool stationaryCandidateUnusedCapable(const uwbNborSlot_t *nbor)
{
    return !stationaryAnchorTried(nbor->address) && nbor->nbors >= uwbSettings.goodScanMinAnchors;
}

static bool stationaryCandidateUnused(const uwbNborSlot_t *nbor)
{
    return !stationaryAnchorTried(nbor->address);
}

static void stationarySessionStart(void)
{
    stationarySession.state = STATIONARY_SESSION_ACTIVE;
    stationarySession.attempts = 0;
    stationarySession.attemptInProgress = false;
    stationarySession.waitStart = lib_time->getTimestampS();
    requestStationaryScan = true;
}

static void stationarySessionFailed(void)
{
    uint32_t backoffMax = asProximitySettings.updateRateSeconds;

    requestStationaryScan = false;
    if (uwbSettings.stationaryRetryPeriod == 0 || stationarySession.backoffS >= backoffMax)
    {
        // Retries off, or the periodic stationary update comes first anyway
        LOG(LVL_INFO, "Stationary session failed, no retry");
        stationarySession.state = STATIONARY_SESSION_IDLE;
        return;
    }
    stationarySession.state = STATIONARY_SESSION_BACKOFF;
    stationarySession.retryAt = lib_time->getTimestampS() + stationarySession.backoffS;
    LOG(LVL_INFO, "Stationary session failed, retry in %u s", stationarySession.backoffS);
    stationarySession.backoffS *= 2;
    if (stationarySession.backoffS > backoffMax)
    {
        stationarySession.backoffS = backoffMax;
    }
}

/* Called when a ranging of the session has finished, before rangingSlotReady() */
static void stationarySessionAttemptDone(void)
{
    rangingQuality_t q;
    bool servingLosOk, good;

    stationarySession.attemptInProgress = false;
    if (stationarySession.state != STATIONARY_SESSION_ACTIVE)
    {
        return; // Cancelled by motion while ranging
    }

    rangingEvaluate(uwbSettings.goodScanMinLos, &q);
    stationarySession.attempts++;

    servingLosOk = (q.servingLos == 0 || q.servingLos >= uwbSettings.goodScanMinLos);
    good = q.rssReceived && q.rseReceived && servingLosOk && q.nborAnchorsGoodLos >= uwbSettings.goodScanMinAnchors;

    LOG(LVL_INFO, "Stationary %d/%d RSS %d RSE %d SLOS %u N %d/%d -> %s", stationarySession.attempts, uwbSettings.stationaryAttempts,
        q.rssReceived, q.rseReceived, q.servingLos, q.nborAnchorsGoodLos, q.nborAnchors, good ? "GOOD" : "BAD");

    if (good)
    {
        stationarySession.state = STATIONARY_SESSION_IDLE;
        stationarySession.backoffS = uwbSettings.stationaryRetryPeriod;
    }
    else if (stationarySession.attempts < uwbSettings.stationaryAttempts)
    {
        requestStationaryScan = true;
        stationarySession.waitStart = lib_time->getTimestampS();
    }
    else
    {
        stationarySessionFailed();
    }
}

/*
 * Which serving anchors a stationary attempt may use.
 * First attempt: the best anchor, or the next anchor of the hopping round (key 29).
 * Retries (or a first attempt that waited too long): an anchor not yet used in this session, preferring
 * one whose own table holds enough anchors to answer with goodScanMinAnchors RSTs.
 */
static bool timerStationaryNborAllowed(const uwbNborSlot_t *nbor)
{
    bool waitExpired = (lib_time->getTimestampS() - stationarySession.waitStart) > STATIONARY_ATTEMPT_WAIT_S;

    if (stationarySession.attempts == 0 && !waitExpired)
    {
        if (uwbSettings.servingAnchorHopping)
        {
            return nborManagerHopIsNborDue(nbor);
        }
        return nbor->isBestNbor;
    }
    if (nborManagerAnyNbor(stationaryCandidateUnusedCapable))
    {
        return stationaryCandidateUnusedCapable(nbor);
    }
    if (nborManagerAnyNbor(stationaryCandidateUnused))
    {
        return stationaryCandidateUnused(nbor);
    }
    return true;
}

/* Run from the slot task: start a backed-off session when due */
static void stationarySessionTick(uint32_t now)
{
    if (stationarySession.state == STATIONARY_SESSION_BACKOFF && now >= stationarySession.retryAt && !asProximityIsDeviceInMotion())
    {
        LOG(LVL_INFO, "Stationary retry session");
        stationarySessionStart();
    }
}

asProtoStatus_e asUWBTimerReadServingAnchorHopping(asProtoValue_t *value)
{
    value->boolean = uwbSettings.servingAnchorHopping;
    return AS_PROTO_STATUS_OK;
}

asProtoStatus_e asUWBTimerWriteServingAnchorHopping(const asProtoValue_t *value)
{
    LOG(LVL_INFO, "WRITE Serving Anchor Hopping: %d", value->boolean);
    if (uwbSettings.servingAnchorHopping != value->boolean)
    {
        // Start a fresh round when the strategy changes
        nborManagerHopReset();
    }
    uwbSettings.servingAnchorHopping = value->boolean;
    asStorageWriteUwbSettings(&uwbSettings, sizeof(uwbSettings));
    return AS_PROTO_STATUS_OK;
}

/* Keys 30 - 33. Ranges are checked by the protocol engine. */
#define UWB_SETTING_UINT_RW(name, field)                                      \
    asProtoStatus_e asUWBTimerRead##name(asProtoValue_t *value)               \
    {                                                                         \
        value->u32 = uwbSettings.field;                                       \
        return AS_PROTO_STATUS_OK;                                            \
    }                                                                         \
    asProtoStatus_e asUWBTimerWrite##name(const asProtoValue_t *value)        \
    {                                                                         \
        LOG(LVL_INFO, "WRITE " #name ": %u", value->u32);                     \
        uwbSettings.field = value->u32;                                       \
        asStorageWriteUwbSettings(&uwbSettings, sizeof(uwbSettings));         \
        return AS_PROTO_STATUS_OK;                                            \
    }

UWB_SETTING_UINT_RW(StationaryAttempts, stationaryAttempts)
UWB_SETTING_UINT_RW(GoodScanMinAnchors, goodScanMinAnchors)
UWB_SETTING_UINT_RW(GoodScanMinLos, goodScanMinLos)
UWB_SETTING_UINT_RW(StationaryRetryPeriod, stationaryRetryPeriod)
#endif

typedef enum
{
    UWB_CHIPSET_CONTROL_STATE_WK1,
    UWB_CHIPSET_CONTROL_STATE_WK2,
    UWB_CHIPSET_CONTROL_STATE_DIS,
    UWB_CHIPSET_CONTROL_STATE_RX,
    UWB_CHIPSET_CONTROL_STATE_TX_RSS,
    UWB_CHIPSET_CONTROL_STATE_TX_RSE,
    UWB_CHIPSET_CONTROL_STATE_TX_RST,
    UWB_CHIPSET_CONTROL_STATE_TX_DIS,
    UWB_CHIPSET_CONTROL_STATE_SLEEP,
} uwbChipsetControlTaskState_e;

typedef enum
{
    UWB_CHIPSET_REQUEST_IDLE,
    UWB_CHIPSET_REQUEST_DISCOVERY,
    UWB_CHIPSET_REQUEST_DISCOVERY_TX, // Only used on an anchor
    UWB_CHIPSET_REQUEST_RANGING,
    UWB_CHIPSET_REQUEST_NBOR_RST, // Only used on an anchor

} uwbChipsetTaskRequested_e;

uwbChipsetControlTaskState_e uwbChipsetControlTaskState;
uwbChipsetTaskRequested_e uwbChipsetTaskRequested;

bool flagReInitRequired;
bool enableRxAfterTx;

uwbNborSlot_t *requireNborRST;

static uint32_t timerNextRS()
{
    uint32_t slotsToRanging = ((SLOTS_NUM_TOTAL - currentSlotIdx) + rangingSlotIdx) % SLOTS_NUM_TOTAL;
    uint32_t timeToRanging = slotsToRanging * TIMER_SLOT_US;
    uint32_t timerOffset = timerGetSlotOffsetUs();
    if (timeToRanging < timerOffset)
    {
        timeToRanging += SLOTS_NUM_TOTAL * TIMER_SLOT_US;
    }
    timeToRanging -= timerOffset;
    LOG(LVL_INFO, "TTR %u", timeToRanging);
    return timeToRanging;
}

uint32_t uwbChipsetControlTask()
{

    while (1)
    {
        // LOG(LVL_INFO, "UWB-Task %d", uwbChipsetControlTaskState);
        switch (uwbChipsetControlTaskState)
        {
        case UWB_CHIPSET_CONTROL_STATE_WK1:
            LOG(LVL_INFO, "UWB-WK1");
            uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_WK2;
            uwbWakeUpSt1();
            uwbSafeSleepActivated = false;
            return 1;
        case UWB_CHIPSET_CONTROL_STATE_WK2:
            switch (uwbChipsetTaskRequested)
            {
            case UWB_CHIPSET_REQUEST_IDLE:
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_SLEEP;
                break;
            case UWB_CHIPSET_REQUEST_DISCOVERY:
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_DIS;
                break;
            case UWB_CHIPSET_REQUEST_DISCOVERY_TX:
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_TX_DIS;
                break;
            case UWB_CHIPSET_REQUEST_RANGING:
#ifdef AS_RTLS_ROLE_TAG
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_RX;
#endif
#ifdef AS_RTLS_ROLE_ANCHOR
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_TX_RSS;
#endif
                break;
            case UWB_CHIPSET_REQUEST_NBOR_RST:
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_TX_RST;
                break;
            }
            uwbWakeUpSt2();
            LOG(LVL_INFO, "UWB-WK2");
            return 3;
        case UWB_CHIPSET_CONTROL_STATE_DIS:
            uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_SLEEP;
            uwbEnableRX();
            LOG(LVL_INFO, "UWB-DIS");
            return 250;
            break;
        case UWB_CHIPSET_CONTROL_STATE_RX:
            uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_SLEEP;
#ifdef APP_LOGIC_DEBUG
            nrf_gpio_pin_set(SIGNAL_B_PIN);
#endif
            uwbEnableRX();
            lastRangingScan = lib_time->getTimestampS();
            LOG(LVL_INFO, "UWB-RX");
            return 28;
        case UWB_CHIPSET_CONTROL_STATE_TX_RSS:
            uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_TX_RSE;
            enableRxAfterTx = true;
#ifdef APP_LOGIC_DEBUG
            nrf_gpio_pin_set(SIGNAL_B_PIN);
#endif
            uwbTransmitMsg(UWB_FUNCTION_CODE_RSS, rangingSlotSequence(), UWB_ADDRESS_BROADCAST, timerNextRS());
            LOG(LVL_INFO, "UWB-TX RSS %d", rangingSlotSequence());
            return 25;
            break;
        case UWB_CHIPSET_CONTROL_STATE_TX_RSE:
            uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_SLEEP;
            enableRxAfterTx = false;
            uwbDisableRX();
#ifdef APP_LOGIC_DEBUG
            nrf_gpio_pin_set(SIGNAL_B_PIN);
#endif
            uwbTransmitMsg(UWB_FUNCTION_CODE_RSE, rangingSlotSequence(), UWB_ADDRESS_BROADCAST, timerNextRS());
            App_Scheduler_addTask_execTime(rangingSlotReady, 2, 500); // Delay this by 2mS
            LOG(LVL_INFO, "UWB-TX RSE");
            return 2;
            break;
        case UWB_CHIPSET_CONTROL_STATE_TX_RST:
            uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_SLEEP;
            enableRxAfterTx = false;
#ifdef APP_LOGIC_DEBUG
            nrf_gpio_pin_set(SIGNAL_A_PIN);
#endif
            uwbTransmitMsg(UWB_FUNCTION_CODE_RST, 0, requireNborRST->address, timerNextRS()); // Still to add dst address
            LOG(LVL_INFO, "UWB-TX RST");
            return 2;
            break;
        case UWB_CHIPSET_CONTROL_STATE_TX_DIS:
            uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_SLEEP;
            enableRxAfterTx = false;
            uwbTransmitMsg(UWB_FUNCTION_CODE_NBOR_DISCOVERY, 0, UWB_ADDRESS_BROADCAST, timerNextRS()); // Still to add dst address
            LOG(LVL_INFO, "UWB-TX DIS");
            return 2;
            break;
        case UWB_CHIPSET_CONTROL_STATE_SLEEP:
            LOG(LVL_INFO, "UWB-SLEEP");
#ifdef APP_LOGIC_DEBUG
            nrf_gpio_pin_clear(SIGNAL_A_PIN);
            nrf_gpio_pin_clear(SIGNAL_B_PIN);
#endif
            // Check if we have comms with DW1000
            flagReInitRequired = !uwbDisableRX();
            asUWBSleep();
            if (uwbChipsetTaskRequested == UWB_CHIPSET_REQUEST_DISCOVERY || uwbChipsetTaskRequested == UWB_CHIPSET_REQUEST_RANGING)
            {
                LOG(LVL_INFO, "Printing Slots");
                nborManagerPrintSlots();
            }
#ifdef AS_RTLS_ROLE_TAG
            nborManagerProcessForBestAnchor();
            if (uwbChipsetTaskRequested == UWB_CHIPSET_REQUEST_RANGING)
            {
                if (stationarySession.attemptInProgress)
                {
                    stationarySessionAttemptDone(); // Evaluates the slot, so before rangingSlotReady()
                }
                rangingSlotReady();
                // App_Scheduler_addTask_execTime(rangingSlotReady, APP_SCHEDULER_SCHEDULE_ASAP, 500); // Delay this by 2mS
            }
#endif
            uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_IDLE;
            LOG(LVL_INFO, "UWB-IDLE");
            return APP_SCHEDULER_STOP_TASK;
        default:
            LOG(LVL_INFO, "UWB-Unknown State");
            return APP_SCHEDULER_STOP_TASK;
            break;
        }
    }
}

#define WIREPAS_DISCONNECTED_TIME_SECONDS 300

/*
 * Period of the UWB sleep guard while UWB is idle.
 * A sleeping DW3000 cannot be queried without waking it (DWT_WAKE_CSN: any CS low edge is a wake request),
 * so instead of polling its state, it is periodically re-initialised, which always ends with it in sleep.
 */
#define UWB_SLEEP_GUARD_PERIOD_S 600

uint32_t uwbReInitTask()
{
    LOG(LVL_INFO, "UWB-REINIT");
    // asUWBInit resets the DW3000 and always ends by putting it to sleep
    asUWBInit();
    // The SPIM is left enabled by asUWBInit, close it. It is re-opened by the next wakeup.
    asSPIClose();
    return APP_SCHEDULER_STOP_TASK;
}

// uint32_t devices[8] = {111151473, 59005298, 1590757103, 352154702, 1379507639, 186557761, 1921032838, 1330726730};

#ifdef AS_RTLS_ROLE_ANCHOR
static uint32_t getDeviceOffset(uwbNborSlot_t *nborSlot)
{

    if (asProximitySettings.rstSlotOffset == 0)
    {
        // This is the default and in this case we will simply use a random offset
        return nborSlot->slotOffset + (Random_get32() % 20);
    }
    // If we are here it means we have been assigned an offset
    return nborSlot->slotOffset + (asProximitySettings.rstSlotOffset % 20);
}
#endif

#define TIMER_TICK_TASK_EXEC_TIME_US 500

/*
 * Slot processing, run as a scheduler task (task context) from the RTC0 interrupt.
 * Stack services, SPI and logging are not safe from the fast interrupt, so everything
 * apart from the slot timing itself is done here.
 */
static uint32_t timerTickTask()
{

    uint32_t currentTimestamp = lib_time->getTimestampS();
    static uint32_t lastConnectionToSinkTimestamp = 0;
    static uint32_t lastSleepCheckTimestamp = 0;

#ifdef AS_RTLS_ROLE_TAG
    uwbNborSlot_t *requireNborRST;
    bool isMotionScan = false;
#endif

    // If we are connected to the sink we establish the last time we had a connection to the sink. This is used to determine if we are offline or not.
    if (asWirepasSinkRouteEstablished())
    {
        lastConnectionToSinkTimestamp = currentTimestamp;
    }

    if (currentSlotIdx % 20 == 0)
    {
        LOG(LVL_INFO, "Wirepas %s", asWirepasSinkRouteEstablished() ? "Connected" : "Disconnected");
    }

    // WP connection and UWB Operation
    if ((!asWirepasSinkRouteEstablished() && (lib_time->getTimestampS() - lastConnectionToSinkTimestamp) > WIREPAS_DISCONNECTED_TIME_SECONDS) || !asProximitySettings.uwbOperationEnabled || asProximitySettings.mode == AS_MODE_INVENTORY)
    // if ((!asWirepasSinkRouteEstablished() && (lib_time->getTimestampS() - lastConnectionToSinkTimestamp) > WIREPAS_DISCONNECTED_TIME_SECONDS))
    {
        // LOG(LVL_INFO, "WP Disconnected");
        //  Ensure device is in sleep.
        if (uwbChipsetTaskRequested == UWB_CHIPSET_REQUEST_IDLE)
        {
            if ((currentTimestamp - lastSleepCheckTimestamp) > UWB_SLEEP_GUARD_PERIOD_S)
            {
                lastSleepCheckTimestamp = currentTimestamp;
                LOG(LVL_INFO, "UWB Sleep Guard");
                App_Scheduler_addTask_execTime(uwbReInitTask, APP_SCHEDULER_SCHEDULE_ASAP, 500);
            }
        }
    }
    else
    {
#ifdef AS_RTLS_ROLE_TAG
        stationarySessionTick(currentTimestamp);

        if (requestStationaryScan || requestMotionScan)
        {
            // Discovery
            if ((currentTimestamp - lastDiscoveryScan) >= 10)
            {
                LOG(LVL_INFO, "DISCOVERY");
                lastDiscoveryScan = lib_time->getTimestampS();
                uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_DISCOVERY;
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_WK1;
                App_Scheduler_addTask_execTime(uwbChipsetControlTask, APP_SCHEDULER_SCHEDULE_ASAP, 500);
            }
            // Ranging
            if (uwbChipsetTaskRequested == UWB_CHIPSET_REQUEST_IDLE)
            {
                // Check if we have a valid nbor (SA) to work with
                if ((requireNborRST = nborManagerRSAvailable(currentSlotIdx)) != NULL)
                {
                    // Motion
                    if (requestMotionScan)
                    {
                        requestMotionScan = false;
                        isMotionScan = true;
                        LOG(LVL_INFO, "R Motion %u %d", requireNborRST->address, requireNborRST->nbors);
                        uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_WK1;
                        uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_RANGING;
                        rangingStart(isMotionScan);
                        App_Scheduler_addTask_execTime(uwbChipsetControlTask, requireNborRST->slotOffset - 2, 500);
                    }
                    else if (requestStationaryScan && !asProximityIsDeviceInMotion() && timerStationaryNborAllowed(requireNborRST))
                    {
                        requestStationaryScan = false;
                        isMotionScan = false;
                        if (uwbSettings.servingAnchorHopping && stationarySession.attempts == 0)
                        {
                            nborManagerHopMarkUsed(requireNborRST);
                        }
                        if (stationarySession.attempts < STATIONARY_ATTEMPTS_MAX)
                        {
                            stationarySession.tried[stationarySession.attempts] = requireNborRST->address;
                        }
                        stationarySession.attemptInProgress = true;
                        LOG(LVL_INFO, "R Stationary %u %d att %d%s", requireNborRST->address, requireNborRST->nbors, stationarySession.attempts + 1, uwbSettings.servingAnchorHopping ? " (hop)" : "");
                        uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_WK1;
                        uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_RANGING;
                        rangingStart(isMotionScan);
                        App_Scheduler_addTask_execTime(uwbChipsetControlTask, requireNborRST->slotOffset - 2, 500);
                    }
                }
                else if (!nborManagerNborsAvailable())
                {
                    // Since we are not near any HR Anchors, we have to abondon
                    LOG(LVL_INFO, "No Nbors Available!");
                    requestMotionScan = false;
                    if (requestStationaryScan && stationarySession.state == STATIONARY_SESSION_ACTIVE)
                    {
                        stationarySessionFailed(); // Clears requestStationaryScan
                    }
                    requestStationaryScan = false;
                }
            }
        }
        else if (uwbChipsetTaskRequested == UWB_CHIPSET_REQUEST_IDLE)
        {
            if ((currentTimestamp - lastSleepCheckTimestamp) > UWB_SLEEP_GUARD_PERIOD_S)
            {
                lastSleepCheckTimestamp = currentTimestamp;
                LOG(LVL_INFO, "UWB Sleep Guard");
                App_Scheduler_addTask_execTime(uwbReInitTask, APP_SCHEDULER_SCHEDULE_ASAP, 500);
            }
        }

#endif
// Anchor
#ifdef AS_RTLS_ROLE_ANCHOR
        static uint32_t lastDiscoveryTimestamp;
        static bool startupDiscoveryDone;
        if (uwbCollisionDetected)
        {
            LOG(LVL_INFO, "Collision Detected");
            uwbCollisionDetected = false;
            timerAssignRangingSlot();
        }
        // We can only requires a new operation if we are idle
        if (uwbChipsetTaskRequested == UWB_CHIPSET_REQUEST_IDLE)
        {
            if (currentSlotIdx == rangingSlotIdx)
            {
                LOG(LVL_INFO, "Run: Ranging");
                uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_RANGING;
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_WK1;
                App_Scheduler_addTask_execTime(uwbChipsetControlTask, APP_SCHEDULER_SCHEDULE_ASAP, 500);
            }
            else if ((requireNborRST = nborManagerRequireNborRST(currentSlotIdx)) != NULL)
            {
                LOG(LVL_INFO, "Run: NBOR RST");
                uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_NBOR_RST;
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_WK1;
                App_Scheduler_addTask_execTime(uwbChipsetControlTask, 3 + getDeviceOffset(requireNborRST), 500);
            }
            else if ((currentSlotIdx % 5) == 0)
            {
                uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_DISCOVERY_TX;
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_WK1;
                App_Scheduler_addTask_execTime(uwbChipsetControlTask, APP_SCHEDULER_SCHEDULE_ASAP, 500);
                LOG(LVL_INFO, "Run: TX Discovery");
            }
            else if ((currentTimestamp - lastDiscoveryTimestamp) > DISCOVERY_CYCLE_TIME_SEC)
            {
                lastDiscoveryTimestamp = currentTimestamp;
                uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_DISCOVERY;
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_WK1;
                App_Scheduler_addTask_execTime(uwbChipsetControlTask, APP_SCHEDULER_SCHEDULE_ASAP, 500);
            }
            else if (!startupDiscoveryDone && currentTimestamp > 30) // We wait 30 seconds to allow the system to settle before doing a discovery scan
            {
                LOG(LVL_INFO, "Run: Startup Discovery");
                startupDiscoveryDone = true;
                lastDiscoveryTimestamp = currentTimestamp;
                uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_DISCOVERY;
                uwbChipsetControlTaskState = UWB_CHIPSET_CONTROL_STATE_WK1;
                App_Scheduler_addTask_execTime(uwbChipsetControlTask, APP_SCHEDULER_SCHEDULE_ASAP, 500);
            }
        }
        else if (currentSlotIdx == rangingSlotIdx)
        {
            // If we are here it means we have a collision of some event with the ranging slot.
            if (uwbChipsetTaskRequested == UWB_CHIPSET_REQUEST_NBOR_RST)
            {
                // It means we have a collision of the Ranging slot with a NBOR_RST. We will skip the NBOR_RST and re-assign ranging slot
                LOG(LVL_INFO, "Ranging Slot Collision with NBOR_RST. Re-assigning Ranging Slot");
                timerAssignRangingSlot();
            }
            if (uwbChipsetTaskRequested == UWB_CHIPSET_REQUEST_DISCOVERY_TX)
            {
                // Every slot is 50mS and the discovery slot occurs at 5, 10, 15 and ranging has priority.  We should not get here but just in case.
                LOG(LVL_INFO, "Ranging Slot Collision with TX Dis. Re-assigning Ranging Slot");
                timerAssignRangingSlot();
            }
        }
#endif
    }
    return APP_SCHEDULER_STOP_TASK;
}

/*
 * Fast interrupt: only keep the slot timing here and defer the rest to timerTickTask.
 */
static void RTC0_interrupt_handler(void)
{
    if (NRF_RTC0->EVENTS_COMPARE[0] != 0)
    {
        NRF_RTC0->EVENTS_COMPARE[0] = 0;

        NRF_RTC0->CC[0] += TIMER_SLOT_TICK;
        currentSlotIdx++;
        currentSlotIdx %= SLOTS_NUM_TOTAL; // Wrap around

        currentSlotStartTimestampHp = lib_time->getTimestampHp();

        App_Scheduler_addTask_execTime(timerTickTask, APP_SCHEDULER_SCHEDULE_ASAP, TIMER_TICK_TASK_EXEC_TIME_US);
    }
}

/*This function is called once to asign a ranging slot within the available options*/
static void timerAssignRangingSlot()
{
    uint32_t deviceAddress;
    lib_settings->getNodeAddress(&deviceAddress);

    // Assign the ranging slot
    rangingSlotIdx = Random_get16() % SLOTS_NUM_TOTAL;

    LOG(LVL_INFO, "Assigned Slot %d", rangingSlotIdx);
}

void asTimerInit()
{
    // Setup the Timer Interrupt
    NRF_RTC0->TASKS_STOP = 1;
    NRF_RTC0->TASKS_CLEAR = 1;
    NRF_RTC0->CC[0] = 0;
    NRF_RTC0->EVENTS_COMPARE[0] = 0;

    lib_system->clearPendingFastAppIrq(RTC0_IRQn);
    if (lib_system->enableAppIrq(true, RTC0_IRQn, APP_LIB_SYSTEM_IRQ_PRIO_LO, RTC0_interrupt_handler) != APP_RES_OK)
    {
        // Error
        LOG(LVL_INFO, "Error enabling UWB Interrupt");
        return;
    }

    NRF_RTC0->PRESCALER = TIMER_PRESCALER;
    // NRF_RTC0->INTENSET = RTC_INTENSET_TICK_Msk;
    NRF_RTC0->TASKS_CLEAR = 1;
    NRF_RTC0->INTENSET = RTC_INTENSET_COMPARE0_Enabled << RTC_INTENSET_COMPARE0_Pos; // taken from Nordic dev zone
    NRF_RTC0->EVTENSET = RTC_EVTENSET_COMPARE0_Enabled << RTC_EVTENSET_COMPARE0_Pos;
    NRF_RTC0->CC[0] = TIMER_1S_TICK;
    NRF_RTC0->TASKS_START = 1;

    rangingInit();

    nborManagerInit();

#ifdef AS_RTLS_ROLE_TAG
    timerLoadSettings();
    stationarySession.state = STATIONARY_SESSION_IDLE;
    stationarySession.backoffS = uwbSettings.stationaryRetryPeriod;
#endif

    timerAssignRangingSlot();

    currentSlotIdx = 0;
    lastRangingScan = 0;
    lastDiscoveryScan = 0;
    uwbChipsetTaskRequested = UWB_CHIPSET_REQUEST_IDLE;

    uwbCollisionDetected = false;
}

void timerStop()
{
    NRF_RTC0->TASKS_CLEAR = 1;
    NRF_RTC0->TASKS_STOP = 1;
}

uint32_t timerGetSlotOffsetUs()
{
    uint32_t currentTimestampHP = lib_time->getTimestampHp();
    return lib_time->getTimeDiffUs(currentTimestampHP, currentSlotStartTimestampHp);
}

int16_t timerGetSlotForNbor(uint16_t nextSlotIn, uint8_t nborSlotIdx)
{
    uint16_t idealSlotIdx = (currentSlotIdx + nextSlotIn) % SLOTS_NUM_TOTAL;
    return idealSlotIdx;
}

void asUWBTimerRequestMotionScan()
{
    requestMotionScan = true;
#ifdef AS_RTLS_ROLE_TAG
    // The tag is moving: any stationary session or retry no longer describes the current position
    if (stationarySession.state != STATIONARY_SESSION_IDLE)
    {
        LOG(LVL_INFO, "Stationary session cancelled by motion");
    }
    stationarySession.state = STATIONARY_SESSION_IDLE;
    requestStationaryScan = false;
#endif
}

void asUWBTimerRequestStationaryScan()
{
#ifdef AS_RTLS_ROLE_TAG
    // A new stationary request (end of motion or periodic update) starts a new session with a fresh backoff
    stationarySession.backoffS = uwbSettings.stationaryRetryPeriod;
    stationarySessionStart();
#else
    requestStationaryScan = true;
#endif
}

void asUWBTimerInidicateCollisionDetected()
{
    uwbCollisionDetected = true;
}
