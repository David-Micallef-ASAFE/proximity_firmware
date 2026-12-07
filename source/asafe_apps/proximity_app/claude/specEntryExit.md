# Entry/Exit Detection – Requirements Specification

| Item     | Value                                                      |
|----------|------------------------------------------------------------|
| Version  | 0.2 (draft)                                                |
| Date     | 2026-12-02                                                 |
| Based on | [`proposalEntryExit.md`](proposalEntryExit.md), all questions answered |

Requirement wording: **shall** = mandatory, **should** = recommended.
IDs: `ANC` = anchor firmware, `TAG` = tag firmware, `MSG` = message format, `CFG` = settings, `CLD` = cloud.

---

## 1. Overview

- Door anchors send a dedicated BLE advert.
- Tags listen for it and send **proximity reports** (endpoint 50).
- Tags also send a dedicated **entry/exit heartbeat** (endpoint 51), which carries their link to the network.
- The tag keeps **no** entry/exit state. The cloud works out entries, exits and the door used from the timing of the two streams.

The existing status message (endpoint 10, `as_status.c`) is unchanged.

---

## 2. Anchor requirements

| ID     | Requirement |
|--------|-------------|
| ANC-01 | When `doorAdvertEnabled` is true, the anchor **shall** send the door advert (§4.1) using `lib_beacon_tx`, while the Wirepas stack runs. |
| ANC-02 | The advert interval **shall** be `DOOR_ADVERT_INTERVAL_MS` (123 ms, ≈ 8.1 Hz) on all three advertising channels. |
| ANC-03 | The advert TX power **shall** be `DOOR_ADVERT_TX_POWER_DBM`. |
| ANC-04 | Writing `doorAdvertEnabled` **shall** take effect without a reset. |
| ANC-05 | The door advert **shall not** be sent in `AS_MODE_INVENTORY` or while the node is not provisioned. |
| ANC-06 | The door advert **shall not** run while the bare-metal manufacturing beacon runs. |

---

## 3. Tag requirements

### 3.1 General

| ID     | Requirement |
|--------|-------------|
| TAG-01 | All entry/exit functions **shall** run only when `entryExitEnabled` is true, the node is provisioned, and the mode is `AS_MODE_RUN`. |
| TAG-02 | Writing `entryExitEnabled` **shall** take effect without a reset. |
| TAG-03 | Entry/exit **shall not** run while the bare-metal manufacturing beacon runs. |

### 3.2 Connected state

| ID     | Requirement |
|--------|-------------|
| TAG-10 | The tag **shall** count as **connected** only when both are true: (a) `lib_state->getRouteInfo()` gives `APP_LIB_STATE_ROUTE_STATE_VALID`, and (b) the `lib_state->getNbors()` entry whose address equals `next_hop` has `last_update` ≤ `nextHopTimeout`. |
| TAG-11 | If no neighbour entry matches `next_hop`, the tag **shall** count as not connected. |
| TAG-12 | The connected state **shall** be checked once per second. |
| TAG-13 | The function **should** replace or extend `asWirepasSinkRouteEstablished()` in `as_wirepas.c`. |

### 3.3 BLE scanning

| ID     | Requirement |
|--------|-------------|
| TAG-20 | The tag **shall** scan with `lib_beacon_rx` on all advertising channels, for `PROX_SCAN_WINDOW_MS` (250 ms) every `PROX_SCAN_PERIOD_MS` (1000 ms). |
| TAG-21 | Scanning **shall** be active while (a) the tag is in motion (`asProximityIsDeviceInMotion()`), or (b) a proximity episode is open, or (c) a connection-change scan is running (TAG-23). |
| TAG-22 | The scanner callback runs in IRQ context. It **shall** only check the namespace and advert type (`0x01`), copy the anchor serial number and RSSI into a queue, and return. All other processing **shall** run in a scheduler task. |
| TAG-23 | When the connected state changes, in either direction, the tag **shall** scan for `connChangeScanTime` seconds even when stationary. `0` turns this off. |
| TAG-24 | A BLE scan window **shall not** start while a Wirepas neighbour or network scan runs (stack events `SCAN_STARTED` / `SCAN_STOPPED`). |

### 3.4 Proximity episodes

| ID     | Requirement |
|--------|-------------|
| TAG-30 | In each scan window, the tag **shall** keep the strongest RSSI per door anchor. |
| TAG-31 | An episode **shall** start when a door anchor's window RSSI is ≥ −`proxEnterRssi` dBm. |
| TAG-32 | A window **shall** count as "out" for the episode's anchor when that anchor is not heard, or is heard below −(`proxEnterRssi` + `proxLeaveHysteresis`) dBm. |
| TAG-33 | An episode **shall** end after `proxLeaveWindows` consecutive "out" windows. Windows that did not run because no scanning was active (TAG-21) do not count. |
| TAG-34 | At most one episode **shall** be open at a time. A different door anchor meeting TAG-31 **shall** end the current episode and start a new one. |
| TAG-35 | Each episode **shall** record: episode number (uint8, wraps), door serial, start time, last-sighting time, strongest RSSI. Times are uptime seconds (`lib_time->getTimestampS()`). |
| TAG-36 | No message **shall** be sent when an episode ends. |

### 3.5 Proximity reporting and buffer

| ID     | Requirement |
|--------|-------------|
| TAG-40 | The tag **shall** keep an episode buffer of `EE_BUFFER_SIZE` (10) slots, one per episode. Each slot holds the TAG-35 data, open/closed state, an *unsent* flag and an in-flight tracking ID. |
| TAG-41 | While connected, the tag **shall** send a proximity report (§4.2) when an episode starts, then every `proxReportPeriod` seconds while it stays open. |
| TAG-42 | While not connected, no report **shall** be sent. Changes to an episode **shall** update its slot in place and set *unsent*. |
| TAG-43 | On becoming connected, the tag **shall** first send the entry/exit heartbeat (TAG-51), then one report for every slot with *unsent* set, oldest first. |
| TAG-44 | Reports **shall** be sent with `APP_LIB_DATA_SEND_FLAG_TRACK` and a tracking ID linked to the slot. |
| TAG-45 | On tracking `success == true`, *unsent* **shall** be cleared, unless the slot changed while the report was in flight. |
| TAG-46 | On tracking `success == false`, or if no tracking result arrives within `EE_TRACK_TIMEOUT_S`, the report **shall** be sent again when connected. There is no retry limit. |
| TAG-47 | A slot **shall** be freed when its episode is closed, *unsent* is clear, and nothing is in flight. |
| TAG-48 | When a new episode starts and the buffer is full, the oldest closed episode **shall** be dropped. The open episode is never dropped. |
| TAG-49 | `startAgeS` and `lastAgeS` **shall** be computed when the report is built for sending, not when the episode was recorded. |

### 3.6 Entry/exit heartbeat

| ID     | Requirement |
|--------|-------------|
| TAG-50 | While connected, the tag **shall** send the entry/exit heartbeat (§4.3) every `eeHeartbeatPeriod` seconds. |
| TAG-51 | On becoming connected, the tag **shall** send a heartbeat at once and restart the period timer. Such heartbeats **shall** be at least `EE_HB_MIN_GAP_S` apart, so a flapping connection does not flood the network. |
| TAG-52 | The heartbeat **shall** be separate from the existing status message, which stays unchanged on endpoint 10 at `heartbeatPeriodSeconds`. |
| TAG-53 | The heartbeat **shall** be sent without tracking and without retries. A missed heartbeat is information for the cloud. |

### 3.7 Fast reconnection

| ID     | Requirement |
|--------|-------------|
| TAG-60 | When `fastReconnectEnabled` is true and an episode starts while not connected, the tag **shall** call `lib_state->startScanNbors()`. It calls it once per episode, and only after the episode start has been recorded. |
| TAG-61 | While that scan runs, BLE scan windows **shall** be skipped (TAG-24). Skipped windows do not count toward ending the episode (TAG-33). |

### 3.8 Storage

| ID     | Requirement |
|--------|-------------|
| TAG-70 | Entry/exit settings **shall** be stored in a **new** secure-storage record, `AS_ENTRY_EXIT_RECORD_TAG` = `0x00010001`, not in `asProximitySettings_t`. Adding fields to `asProximitySettings_t` changes its size. `asStorageInit` then sees a length mismatch and reloads **all** defaults after the OTAP, including heartbeat and mode. |
| TAG-71 | If the record is missing or the wrong length, the defaults in §5.1 **shall** be loaded and written. |
| TAG-72 | Episode buffer contents **shall not** be persisted. A reset loses buffered reports. |
| ANC-07 | On the anchor, `doorAdvertEnabled` **shall** be stored in the same `0x00010001` record, which has an anchor-specific layout. |

---

## 4. Message and advert formats

All multi-byte fields are little-endian and structs are packed, unless stated otherwise.

### 4.1 Door advert (anchor → BLE)

Same frame as the bare-metal beacon (`bleBareMetalBeacon.md` §3) except for the fields below.

| Field             | Value                                                                       |
|-------------------|-----------------------------------------------------------------------------|
| PDU type          | `ADV_NONCONN_IND`, random address                                           |
| AdvA              | Same layout as bare-metal beacon §3.4: device type, mode, serial (LSB first) |
| Namespace         | `12 1F 7D DE 12 84 E4 DF F9 C9` = SHA-1(`www.asafe.com/proximity`)[0..9]    |
| Instance byte 0   | Advert type: `0x00` reserved, `0x01` entry/exit, `0x02` proximity           |
| Instance byte 1–5 | Reserved, `0x00`                                                            |
| Ranging data      | TX power at 0 m, matching `DOOR_ADVERT_TX_POWER_DBM`                        |

### 4.2 Proximity report (tag → cloud)

Destination endpoint `EE_ENDPOINT_REPORT_DST` = **50**. Source endpoint as in §5.3.

| Offset | Field     | Type   | Description                                                    |
|--------|-----------|--------|----------------------------------------------------------------|
| 0      | version   | uint8  | `1`                                                            |
| 1      | type      | uint8  | `0x01` = door proximity                                        |
| 2      | sequence  | uint8  | Report sequence, +1 per new report, wraps. Same value on a resend. |
| 3      | episode   | uint8  | Episode number, wraps                                          |
| 4      | door      | uint32 | Door anchor serial number                                      |
| 8      | startAgeS | uint16 | Seconds from episode start to report build, saturates at 65535 |
| 10     | lastAgeS  | uint16 | Seconds from last sighting to report build, saturates          |
| 12     | maxRssi   | int8   | Strongest RSSI in the episode so far, dBm                      |
| 13     | flags     | uint8  | bit 0: episode is closed. bit 1: first report since boot. Bits 2–7 reserved, 0. |

Total **14 bytes**.

### 4.3 Entry/exit heartbeat (tag → cloud)

Destination endpoint `EE_ENDPOINT_HEARTBEAT_DST` = **51**. Source endpoint as in §5.3.

| Offset | Field       | Type   | Description                                                         |
|--------|-------------|--------|---------------------------------------------------------------------|
| 0      | version     | uint8  | `1`                                                                 |
| 1      | sequence    | uint8  | +1 per heartbeat, wraps                                             |
| 2      | flags       | uint8  | bit 0: sent because the tag just connected (TAG-51). bit 1: first heartbeat since boot. bit 2: an episode is open. Bits 3–7 reserved. |
| 3      | nextHop     | uint32 | Next hop address (`routeInfo.next_hop`)                             |
| 7      | nextHopRssi | int8   | `norm_rssi` of the next hop from `getNbors()`                       |
| 8      | routeCost   | uint8  | `routeInfo.cost`                                                    |
| 9      | openDoor    | uint32 | Door serial of the open episode, `0` if none                        |

Total **13 bytes**.

---

## 5. Configuration

### 5.1 Remote settings (CBOR protocol keys)

All new keys use the existing key table in `as_protocol.c` and must be added to `cbor-device-cloud-protocol.md`. The protocol only has unsigned integers, so RSSI thresholds are stored as magnitudes (`60` means −60 dBm).

| Key | Name                  | Device | Type | Range    | Default | Unit | Description |
|-----|-----------------------|--------|------|----------|---------|------|-------------|
| 19  | `entryExitEnabled`     | Tag    | Bool | –        | `false` | –    | Master switch for scanning, reports and the entry/exit heartbeat (TAG-01). |
| 20  | `eeHeartbeatPeriod`    | Tag    | UINT | 10–3600  | 60      | s    | Entry/exit heartbeat period (TAG-50). |
| 21  | `proxEnterRssi`        | Tag    | UINT | 20–100   | 60      | −dBm | Episode starts at RSSI ≥ −value (TAG-31). |
| 22  | `proxLeaveHysteresis`  | Tag    | UINT | 0–30     | 6       | dB   | Leave threshold = enter threshold − value (TAG-32). |
| 23  | `proxLeaveWindows`     | Tag    | UINT | 1–30     | 3       | windows (s) | Consecutive "out" windows that end an episode (TAG-33). |
| 24  | `proxReportPeriod`     | Tag    | UINT | 10–300   | 30      | s    | Report period while an episode is open (TAG-41). |
| 25  | `nextHopTimeout`       | Tag    | UINT | 2–60     | 6       | s    | Maximum next-hop `last_update` for "connected" (TAG-10). |
| 26  | `connChangeScanTime`   | Tag    | UINT | 0–60     | 15      | s    | Scan time after a connection change, 0 = off (TAG-23). |
| 27  | `fastReconnectEnabled` | Tag    | Bool | –        | `true`  | –    | Force a Wirepas scan when an episode starts while disconnected (TAG-60). |
| 28  | `doorAdvertEnabled`    | Anchor | Bool | –        | `false` | –    | Send the door advert (ANC-01). |

Existing setting with a new required value:

| Key | Name        | Device | Note |
|-----|-------------|--------|------|
| 9   | `Heartbeat` | All    | Unchanged. Status message period. Entry/exit does **not** depend on it, because it has its own heartbeat (key 20). |

### 5.2 Compile-time constants (defines)

| Define                      | Device | Value                     | Description |
|-----------------------------|--------|---------------------------|-------------|
| `DOOR_ADVERT_INTERVAL_MS`   | Anchor | 123                       | Advert interval (≥ `APP_LIB_BEACON_TX_MIN_INTERVAL`). |
| `DOOR_ADVERT_TX_POWER_DBM`  | Anchor | 0                         | Advert TX power. |
| `DOOR_ADVERT_NAMESPACE`     | Both   | `12 1F 7D DE 12 84 E4 DF F9 C9` | Entry/exit namespace. |
| `DOOR_ADVERT_TYPE_ENTRY_EXIT` | Both | `0x01`                    | Instance byte 0. |
| `PROX_SCAN_WINDOW_MS`       | Tag    | 250                       | BLE scan window. |
| `PROX_SCAN_PERIOD_MS`       | Tag    | 1000                      | BLE scan period. |
| `EE_BUFFER_SIZE`            | Tag    | 10                        | Episode buffer slots. |
| `EE_TRACK_TIMEOUT_S`        | Tag    | 60                        | Resend if no tracking callback by then. |
| `EE_HB_MIN_GAP_S`           | Tag    | 10                        | Minimum gap between connect-triggered heartbeats. |
| `EE_ENDPOINT_REPORT_DST`    | Tag    | 50                        | Proximity report destination endpoint. |
| `EE_ENDPOINT_HEARTBEAT_DST` | Tag    | 51                        | Entry/exit heartbeat destination endpoint. |
| `AS_ENTRY_EXIT_RECORD_TAG`  | Both   | `0x00010001`              | Secure-storage record for entry/exit settings. |

### 5.3 Source endpoint

The source endpoint is **not** a setting. It comes from a define chosen by device type, using the same method as `as_status.c`: `ASAFE_ENDPOINT_SRC_SR` or `ASAFE_ENDPOINT_SRC_HR_TAG`. The backend already uses it to identify the application.

---

## 6. Cloud requirements

| ID     | Requirement |
|--------|-------------|
| CLD-01 | Each message's **generation time** **shall** be computed as receive time − Wirepas travel time. For proximity reports, sighting times are also adjusted by `startAgeS` / `lastAgeS`. All rules use generation time, not arrival order. |
| CLD-02 | Reports with the same `(tag, sequence)` within 10 minutes **shall** be treated as duplicates. Reports with the same `(tag, episode)` **shall** be merged into one episode. |
| CLD-03 | A tag **shall** become **absent** when no entry/exit heartbeat has been generated for 3 × `eeHeartbeatPeriod` + 30 s. |
| CLD-04 | Any uplink from an absent tag, on any endpoint, **shall** make it **present** again. |
| CLD-05 | **Exit:** when a tag becomes absent, an exit **shall** be recorded at the time of its last heartbeat. Door = the door of the latest episode whose last sighting is at or after (last heartbeat − 5 minutes), or none. Sightings after the last heartbeat **shall** count, because a leaving tag usually passes the door after its last heartbeat. |
| CLD-06 | **Entry:** when an absent tag becomes present, an entry **shall** be recorded. Door = the door of an episode seen from 60 s before to 15 s after the first uplink, or none. The decision **shall** wait 15 s after the first uplink so that buffered reports can arrive. |
| CLD-07 | A report that arrives after its entry or exit has been recorded without a door **shall** attach its door to that entry or exit. |
| CLD-08 | If at least X % of a site's tags become absent within the same minute, or a sink or gateway of the site reports down, exits **shall not** be recorded for those tags. Instead the cloud **shall** mark an outage. X is a cloud setting. |
| CLD-09 | Entries where the heartbeat shows a weak next-hop link (`nextHopRssi` below a cloud setting) **shall** be flagged, not filtered. |
| CLD-10 | The cloud **shall** keep raw reports and heartbeats so that rules can be replayed after they change. |

---

## 7. Verification

| ID   | Test |
|------|------|
| V-01 | Measure the real door advert rate of a router on a network under load. It must be high enough for about 2 sightings per window. |
| V-02 | Walk-through tests per door: entry, exit, passing inside, passing outside. Check the event and door the cloud records. |
| V-03 | Coverage hole test: a tag stays out of coverage for more than 3.5 minutes inside. Expect a doorless exit then entry. |
| V-04 | Reconnection test: a tag hears the door while disconnected, then connects. Check that the heartbeat and the buffered report both arrive and the cloud records an entry with the door. |
| V-05 | Flapping link: check that connect-triggered heartbeats respect `EE_HB_MIN_GAP_S`. |
| V-06 | OTAP from the current release: existing settings (heartbeat, mode, periods) must be kept, and entry/exit settings must load their defaults (TAG-70). |
| V-07 | Turn `entryExitEnabled` and `doorAdvertEnabled` on and off remotely without a reset. |
