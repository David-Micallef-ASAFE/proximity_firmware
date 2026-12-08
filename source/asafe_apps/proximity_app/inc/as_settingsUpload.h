/* Copyright 2026 ASAFE. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 *
 */

/**
 * \file as_settingsUpload.h
 * \brief Uploads the device settings to the cloud settings service (claude/cbor-device-cloud-protocol.md §10)
 */

#ifndef __AS_SETTINGS_UPLOAD_H_
#define __AS_SETTINGS_UPLOAD_H_

/**
 * \brief   Starts the settings upload: first upload shortly after boot, then every hour.
 *          Call once the node is provisioned.
 */
void asSettingsUploadInit(void);

/**
 * \brief   Requests an upload after a setting was changed. The upload is sent after a short
 *          debounce; further requests during the debounce restart it, so a burst of changes
 *          gives a single upload. Ignored until asSettingsUploadInit() has been called.
 */
void asSettingsUploadRequest(void);

#endif /* __AS_SETTINGS_UPLOAD_H_ */
