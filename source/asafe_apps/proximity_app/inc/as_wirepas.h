/* Copyright 2026 ASAFE. All Rights Reserved.
 *
 * See file LICENSE.txt for full license details.
 *
 */

/**
 * \file as_wirepas.h
 *
 */

#ifndef __AS_WIREPAS_H_
#define __AS_WIREPAS_H_

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "api.h"
#include "node_configuration.h"
#include "app_scheduler.h"

void asWirepasInit();
app_lib_data_send_res_e asWirepasSend(uint8_t *buffer, uint8_t size, uint8_t srcEndpoint, uint8_t destEndpoint, app_lib_data_qos_e priority);
bool asWirepasSinkRouteEstablished();

/* Tracked send: sentCb is called with the given trackingId once the packet has left the node or was discarded */
app_lib_data_send_res_e asWirepasSendTracked(uint8_t *buffer, uint8_t size, uint8_t srcEndpoint, uint8_t destEndpoint,
                                             app_lib_data_tracking_id_t trackingId, app_lib_data_data_sent_cb_f sentCb);

/* Link to the next hop, filled by asWirepasIsConnected() */
typedef struct
{
    app_addr_t nextHop;
    int8_t nextHopRssi; /* norm_rssi of the next hop */
    uint8_t cost;       /* route cost */
} asWirepasLinkInfo_t;

/* Connected = route VALID and the next hop was heard within maxNextHopAgeS seconds (last_update).
   linkInfo may be NULL. */
bool asWirepasIsConnected(uint16_t maxNextHopAgeS, asWirepasLinkInfo_t *linkInfo);

app_lib_data_receive_res_e wirepasDataReceivedCb(const app_lib_data_received_t *data);
void asWirepasResetSettings();

#endif /* __AS_WIREPAS_H_ */