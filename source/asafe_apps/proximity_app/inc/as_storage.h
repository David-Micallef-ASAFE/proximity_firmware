/* Copyright 2026 ASAFE. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 *
 */

/**
 * \file as_provisioning.h
 *
 */

#ifndef __AS_STORAGE_H_
#define __AS_STORAGE_H_

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "api.h"
#include "node_configuration.h"
#include "app_scheduler.h"

void asStorageInit();
void asStorageWriteProximitySettings();

/* Entry/Exit settings record (AS_ENTRY_EXIT_RECORD_TAG). The owner module (asBLEScanner / asBLEAdvertiser)
   defines the layout. Read returns false if the record is missing or not exactly len bytes. */
bool asStorageReadEntryExitSettings(void *data, size_t len);
bool asStorageWriteEntryExitSettings(const void *data, size_t len);

/* UWB settings record (AS_UWB_RECORD_TAG). The UWB timer module defines the layout.
   Read returns false if the record is missing or not exactly len bytes. */
bool asStorageReadUwbSettings(void *data, size_t len);
bool asStorageWriteUwbSettings(const void *data, size_t len);

#endif /* __AS_STORAGE_H_ */