/* Copyright 2026 ASAFE Ltd. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 */

/*
 * \file    as_settingsUpload.c
 * \brief   Settings upload to the cloud settings service (claude/cbor-device-cloud-protocol.md §10).
 *
 *          Sends a NOTIFY holding the current value of every setting this device supports
 *          (keys AS_PROTO_SETTINGS_FIRST_KEY .. AS_PROTO_SETTINGS_LAST_KEY) to destination
 *          endpoint 3:
 *            - once, SETTINGS_UPLOAD_BOOT_DELAY_S after start-up;
 *            - every SETTINGS_UPLOAD_PERIOD_S;
 *            - SETTINGS_UPLOAD_DEBOUNCE_S after a WRITE that changed a setting.
 *          A single scheduler task does all three. Re-adding it reschedules it, which gives the
 *          debounce and restarts the hourly period after each upload.
 */

#include <stdint.h>
#include <stdbool.h>

#include "api.h"
#include "app_scheduler.h"

#include "as_protocol.h"
#include "as_wirepas.h"
#include "as_settingsUpload.h"

#define DEBUG_LOG_MODULE_NAME "AS SETTINGS"
#define DEBUG_LOG_MAX_LEVEL LVL_INFO

#include "debug_log.h"

#define SETTINGS_UPLOAD_PERIOD_S (3600)     // Periodic upload
#define SETTINGS_UPLOAD_BOOT_DELAY_S (30)   // First upload after start-up
#define SETTINGS_UPLOAD_DEBOUNCE_S (5)      // Delay after a settings change
#define SETTINGS_UPLOAD_RETRY_S (10)        // Retry while there is no route to a sink or the send failed
#define SETTINGS_UPLOAD_TASK_EXEC_TIME_US (500)

static uint8_t uploadBuffer[AS_PROTOCOL_MAX_MSG_SIZE];
static uint16_t uploadSequence;
static bool uploadStarted = false;

static uint32_t settingsUploadTask(void)
{
    size_t len;
    app_lib_data_send_res_e res;

    // Hold the upload until there is a route, so it isn't lost while the device is disconnected
    if (!asWirepasSinkRouteEstablished())
    {
        LOG(LVL_DEBUG, "No route to sink, upload delayed");
        return SETTINGS_UPLOAD_RETRY_S * 1000;
    }

    len = asProtocolEncodeSettings(uploadBuffer, sizeof(uploadBuffer), uploadSequence);
    if (len == 0)
    {
        // Can't be built (does not fit in 100 bytes). Retrying won't help: wait for the next period.
        return SETTINGS_UPLOAD_PERIOD_S * 1000;
    }

    res = asWirepasSend(uploadBuffer, (uint8_t)len, AS_PROTOCOL_ENDPOINT_RESPONSE_SRC, AS_PROTOCOL_ENDPOINT_SETTINGS_DST,
                        APP_LIB_DATA_QOS_NORMAL);
    if (res != APP_LIB_DATA_SEND_RES_SUCCESS)
    {
        LOG(LVL_WARNING, "Settings upload send failed: %d", res);
        return SETTINGS_UPLOAD_RETRY_S * 1000;
    }

    uploadSequence++;
    return SETTINGS_UPLOAD_PERIOD_S * 1000;
}

void asSettingsUploadInit(void)
{
    uploadSequence = 0;
    uploadStarted = true;
    App_Scheduler_addTask_execTime(settingsUploadTask, SETTINGS_UPLOAD_BOOT_DELAY_S * 1000,
                                   SETTINGS_UPLOAD_TASK_EXEC_TIME_US);
}

void asSettingsUploadRequest(void)
{
    if (!uploadStarted)
    {
        return;
    }
    App_Scheduler_addTask_execTime(settingsUploadTask, SETTINGS_UPLOAD_DEBOUNCE_S * 1000,
                                   SETTINGS_UPLOAD_TASK_EXEC_TIME_US);
}
