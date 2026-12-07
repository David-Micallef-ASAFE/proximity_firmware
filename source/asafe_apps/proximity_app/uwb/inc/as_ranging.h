/* Copyright 2022 Redlore. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 *
 */

#ifndef __AS_RANGING_H_
#define __AS_RANGING_H_

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "api.h"

/* Quality summary of the ranging slot in progress (tag). Read with rangingEvaluate() before rangingSlotReady(). */
typedef struct
{
    bool rssReceived;           // RSS from the serving anchor received
    bool rseReceived;           // RSE from the serving anchor received
    uint8_t servingLos;         // losQuality of the serving anchor link (0 = not available)
    uint8_t nborAnchors;        // Neighbour anchors heard (RST), serving anchor excluded
    uint8_t nborAnchorsGoodLos; // Of those, with losQuality >= minLos or not available
} rangingQuality_t;

void rangingInit();
void rangingEvaluate(uint8_t minLos, rangingQuality_t *quality);
uint8_t rangingSlotSequence();
uint32_t rangingSlotReady();
void rangingAddAnchor(uint32_t address, uint32_t rst, uint8_t rssi, uint8_t losQuality);
void rangingSlotRSS(uint32_t address, uint32_t rss, uint8_t sequence, uint8_t rssi, uint8_t losQuality);
void rangingSlotRSE(uint32_t rse, uint8_t losQuality);
void rangingStart(bool motionCondition);
bool rangingCommsReceived();

#endif //__RANGING_H_