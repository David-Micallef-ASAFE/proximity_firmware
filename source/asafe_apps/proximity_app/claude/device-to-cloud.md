# Device → Cloud Data Specification

| Item     | Value |
|----------|-------|
| Version  | 0.3 (draft) |
| Date     | 2026-12-02 |
| Firmware | `proximity_app` 1.0.1.5 (includes the F-1 and F-3 fixes, §2.8) |
| Related  | [`cbor-device-cloud-protocol.md`](cbor-device-cloud-protocol.md) (configuration, out of scope here), [`specEntryExit.md`](specEntryExit.md) (entry/exit requirements) |

This document is for the team building the cloud application. It describes the uplink data the devices send and how the cloud should process it. Everything here is taken from the firmware source. Where the firmware behaves in a way the cloud must work around, it is called out (see §2.8).

**In scope:** STATUS, HR TIMING (UWB), ENTRY/EXIT (proximity report + heartbeat), SR SCAN, and how they arrive through the Wirepas gateways (§3), including gateway online/offline status.
**Out of scope:** the CBOR configuration protocol (endpoints 10 downlink / 2 uplink). It is only listed in the endpoint table so the endpoint numbers do not collide.

---

## 0. Overview

### 0.1 Boards in scope

| Board (`target_board`) | `deviceType` | Role | RTLS mode | App area ID | Battery (§2.3.1) | Messages sent |
|---|---|---|---|---|---|---|
| `asMBT02` | 30 | Tag | SR | `0xA20001` | 3 V lithium coin | STATUS, SR SCAN, ENTRY/EXIT |
| `asC10` | 31 | Tag | SR | `0xA20002` | 3 V lithium coin | STATUS, SR SCAN, ENTRY/EXIT |
| `asE9` | 32 | Tag | SR | `0xA20003` | 3 V lithium coin | STATUS, SR SCAN, ENTRY/EXIT |
| `asK4W` | 33 | Tag | HR | `0xA20005` | 3 V lithium coin | STATUS, HR TIMING, ENTRY/EXIT |
| `asC3W` | 34 | Tag | HR | `0xA20004` | Rechargeable Li-ion, read through a divider | STATUS, HR TIMING, ENTRY/EXIT |
| `asAnchorHR` | 36 | Anchor | HR | `0xA20100` | 3.6 V LS14500 pack behind a diode | STATUS, HR TIMING. Sends the BLE proximity advert when proximity advertising is enabled (§1.3). The cloud never receives the advert directly. |
| `asAssetTagHRWithRetrieval` | 37 | Tag | HR | `0xA20006` | 3.6 V LS14500 | STATUS, HR TIMING, ENTRY/EXIT |
| `asAssetTagSRLarge` | 38 | Tag | SR | `0xA20007` | 3.6 V LS14500 | STATUS, SR SCAN, ENTRY/EXIT |

Sources: [`../app_config/`](../app_config/), [`../inc/as_types.h`](../inc/as_types.h).

- `asC3W` is always a tag. The anchor config in [`../app_config/anchor/KKM/C3W.mk`](../app_config/anchor/KKM/C3W.mk) was only used for testing and is never deployed. `asAnchorHR` is the only HR anchor.
- `asAssetTagSRLarge` has UWB hardware enabled but runs in SR mode, so it sends no HR TIMING.
- Device type 35 (`asJIG`) and the `pca10040` DK are test builds and are not covered here.

### 0.2 Endpoint table

All uplink messages are sent with `dest_address = APP_ADDR_ANYSINK` and QoS `NORMAL`. The cloud should **dispatch on the destination endpoint**. The source endpoint does not reliably identify the device class (§2.8).

| Message | Direction | Src EP | Dst EP | Size (bytes) | Sent by | When | Delivery |
|---|---|---|---|---|---|---|---|
| **STATUS** | Device → Cloud | 10, or 31 for K4W/C3W | **10** | 21 | All boards | About 10 s after a provisioned boot, then every `Heartbeat` (key 9, default 3600 s) | Untracked, no retry |
| **HR TIMING** (tag) | Device → Cloud | 31 | **30** | 10 + 10·n, n = 1–9 per frame (≤ 100) | K4W, C3W, AssetTagHRWithRetrieval | After each UWB ranging: every key 12 seconds (default 10 s) while moving, and every key 11 seconds (default 86400 s) while stationary | Untracked, no retry. Up to 3 frames. |
| **HR TIMING** (anchor) | Device → Cloud | 30 | **30** | 10 + 10·n, n = 1–9 per frame (≤ 100) | AnchorHR | Every ranging slot (about every 10 s), **whether or not any tag is listening**, when at least one neighbour anchor answered. About 8,800 messages per anchor per day. | Untracked, no retry. Up to 3 frames. |
| **ENTRY/EXIT report** | Device → Cloud | 10, or 31 for K4W/C3W | **50** | 14 | All tags | When a proximity episode starts, then every key 24 seconds (default 30 s) while it is open. Buffered while disconnected. | **Tracked**, resent until delivered |
| **ENTRY/EXIT heartbeat** | Device → Cloud | 10, or 31 for K4W/C3W | **51** | 13 | All tags | On connect, then every key 20 seconds (default 60 s) while connected | Untracked, no retry |
| **SR SCAN** | Device → Cloud | 10 | **16** | 10 + 10·n, n = 1–8 (≤ 90) | MBT02, C10, E9, AssetTagSRLarge | After each Wirepas neighbour scan that found at least one neighbour. Same schedule as HR tags (keys 11/12). | Untracked, no retry |
| *CBOR request* (out of scope) | Cloud → Device | any | 10 | – | – | – | – |
| *CBOR response* (out of scope) | Device → Cloud | 10 | 2 | – | – | – | – |

Endpoint constants: [`../inc/as_types.h`](../inc/as_types.h) and [`../inc/as_protocol.h`](../inc/as_protocol.h). Destination endpoint 10 is used both for STATUS (uplink) and for CBOR requests (downlink). Direction tells them apart.

Preconditions for sending:

| Message | Only sent when |
|---|---|
| All | Node is provisioned |
| HR TIMING | Mode = RUN (key 15), `UWB Operation Enabled` (key 17) = true (**default false**), and the Wirepas route has been valid within the last 300 s |
| ENTRY/EXIT | Mode = RUN, `Entry/Exit Enabled` (key 19) = true (**default false**), Wirepas stack running. Reports and heartbeats are only sent while connected. |
| SR SCAN | Tag task running (provisioned). It does **not** check mode. |

### 0.3 Conventions

- All multi-byte fields are **little-endian**. All structs are **packed** with no padding.
- "Address" always means the 32-bit **Wirepas node address**. The UWB source address is read from the node address (`getNodeAddress`). The proximity-advert serial is the chip's unique address (`getUniqueAddress`). The two are equal on every board, AnchorHR included, **as long as nothing assigns a different node address**:
  - The node address is first set to `getUniqueAddress()` by `configureNode()` in local provisioning ([`../../../../libraries/local_provisioning/local_provisioning.c`](../../../../libraries/local_provisioning/local_provisioning.c)), or by `configureNodeFromBuildParameters()` in DEVELOPMENT builds.
  - It can only be overwritten in three ways:
    - an app_setup record written with `tools/app_setup.py -a <addr>`. No programming script passes `-a`.
    - provisioning data item 4 (`PROV_DATA_ID_NODE_ADDR`) sent by the Wirepas provisioning server ([`../../../../libraries/provisioning/data.c`](../../../../libraries/provisioning/data.c)).
    - a Wirepas Remote API / gateway write after deployment.
  - **Deployment rule:** the provisioning server and the network tools must not assign node addresses. Under that rule, one address identifies a device across all message types, and the entry/exit `proximityAnchor` field equals that proximity anchor's Wirepas source address.
- Device timestamps are **uptime seconds** (`lib_time->getTimestampS()`), not wall-clock time. No message carries absolute time.
- Every device message reaches the cloud as the `payload` of a Wirepas `PacketReceivedEvent` over MQTT (§3). The gateway adds the source address, endpoints, receive time (`rx_time_ms_epoch`, from a synchronised clock), **travel time** (`travel_time_ms`, end-to-end delay in the mesh), hop count and network address. The cloud needs all of them.

---

## 1. Message structures

### 1.1 STATUS — dst EP 10

Source: [`../as_status.c`](../as_status.c), struct `statusMsg_t` in [`../inc/as_types.h`](../inc/as_types.h).

| Offset | Field | Type | Description |
|---|---|---|---|
| 0 | `deviceType` | uint16 | Board type, see §0.1 (30–38) |
| 2 | `deviceRole` | uint16 | 1 = tag, 2 = anchor, 3 = reserved, never sent. Firmware 1.0.1.4 and earlier sends 2 for types 37 and 38, which are tags (F-1, §2.8). Value 3 was the "proximity anchor" role of a previous system. That role has been removed: a proximity anchor is now an ordinary anchor (role 2) with proximity advertising enabled (§1.3.0). |
| 4 | `sequence` | uint16 | +1 per STATUS, starts at 0 on boot, wraps |
| 6 | `vbat` | uint16 | Battery voltage, **mV** |
| 8 | `wirepasRole` | uint8 | Raw Wirepas role byte, see below |
| 9 | `softwareVersion` | uint32 | App version: `major<<24 \| minor<<16 \| maint<<8 \| dev`. 1.0.1.5 = `0x01000105`. |
| 13 | `wirepasStackVersion` | uint32 | Wirepas stack version, same packing as above |
| 17 | `appAreaId` | uint32 | 24-bit application area ID compiled into the firmware (for example `0xA20005`). Not the full 32-bit OTAP area ID. |

Total **21 bytes**.

`wirepasRole` values (`app_lib_settings_role_e`): `0x00` sink LE, `0x10` sink LL, `0x01` router (headnode) LE, `0x11` router LL, `0x02` subnode LE, `0x12` subnode LL, `0x42` autorole LE, `0x52` autorole LL, `0x04` advertiser.

### 1.2 HR TIMING — dst EP 30

Source: [`../uwb/as_ranging.c`](../uwb/as_ranging.c), [`../uwb/as_uwb.c`](../uwb/as_uwb.c), [`../uwb/as_uwbTimer.c`](../uwb/as_uwbTimer.c).

#### 1.2.1 The UWB exchange behind it

Each HR anchor owns one **ranging slot** in a cycle of 200 slots × 48.83 ms (about 9.77 s). In its slot:

1. The **serving anchor S** broadcasts **RSS** (ranging slot start) with an 8-bit `sequence`.
2. Each **neighbour anchor Nᵢ** that has S in its neighbour table answers with **RST** about 3–22 ms later. The offset is random, or fixed by key 10 `Anchor Slot`.
3. About 25 ms after RSS, S broadcasts **RSE** (ranging slot end).

The anchor and every tag listening in that slot record DW3000 timestamps of these frames. They each send their own HR TIMING message. The cloud joins them (§2.4).

| | `rss` | `rse` | `anchors[k]` |
|---|---|---|---|
| **Serving anchor S** report (src EP 30) | TX time of its RSS | TX time of its RSE | RX time of each neighbour's RST at S |
| **Tag** report (src EP 31) | RX time of S's RSS at the tag | RX time of S's RSE at the tag (0 if missed) | `anchors[0]` = S itself (motion word, §1.2.3). `anchors[1..]` = RX time of each neighbour's RST at the tag. |

The serving anchor of an anchor report is the packet's Wirepas source address. The serving anchor of a tag report is `anchors[0].address` in frame 0.

#### 1.2.2 Frame layout

| Offset | Field | Type | Description |
|---|---|---|---|
| 0 | `messageIdxIndicator` | uint8 | Bits 0–3: total frames in this message (1–3). Bits 4–7: index of this frame (0-based). |
| 1 | `sequence` | uint8 | Ranging slot sequence of serving anchor S. A tag copies it from the RSS, so **the anchor and the tag report the same value** for the same slot. Wraps every 256 slots (about 41.7 min). |
| 2 | `rss` | uint32 | Low 32 bits of the DW3000 timestamp (see §1.2.3) |
| 6 | `rse` | uint32 | Low 32 bits of the DW3000 timestamp. `0` = not received. |
| 10 + 10·k | `anchors[k].address` | uint32 | Wirepas/UWB address of the anchor |
| 14 + 10·k | `anchors[k].rst` | uint32 | Low 32 bits of the RX timestamp of that anchor's RST. On a tag, `anchors[0]` of frame 0 holds the **motion word** instead (§1.2.3). |
| 18 + 10·k | `anchors[k].rssi` | uint8 | Estimated RX power: dBm + 120 (so 30 = −90 dBm). `120` = invalid (§2.8). |
| 19 + 10·k | `anchors[k].losQuality` | uint8 | Line-of-sight estimate of the RX frame, from the DW3000 CIR diagnostics. `0` = not available (also all firmware before this field was filled in). `1`–`255` = 1 + 254 × P(LOS): `1` = NLOS, `255` = LOS. On a tag, `anchors[0]` holds the worse of the RSS and RSE estimates. Interpretation: [uwb-los-quality.md](uwb-los-quality.md). |

Each frame holds up to **9** anchor entries. Up to **20** are collected per slot, so a message has at most 3 frames. Frame length = 10 + 10 × entries. The cloud derives the entry count from the payload length. Every frame repeats `sequence`, `rss` and `rse`, so **each frame can be processed on its own**.

#### 1.2.3 Field encoding

- **DW3000 time unit:** 1 tick = 1 / (128 × 499.2 MHz) ≈ **15.65 ps**, which is ≈ 4.69 mm of light travel. Only the low 32 bits are sent, so values wrap every 2³² ticks ≈ **67.2 ms**. All intervals in one slot are < 30 ms, so differences computed **modulo 2³²** are always correct.
- **Motion word** (tag, frame 0, `anchors[0].rst`):
  - `0` = stationary ranging. A still tag can send several stationary reports in a short burst: up to key 30 attempts per session, each normally with a different serving anchor, plus retry sessions (CBOR protocol §6.4).
  - Otherwise motion ranging: `0x8000 + seconds since the tag's previous HR TIMING`. Decode as `elapsed = word − 0x8000` (uint32 arithmetic). Do not mask bit 15: the seconds are added, not ORed, so ≥ 32768 s carries into bit 16.
  - The first motion report after boot gives the uptime as `elapsed`.

### 1.3 ENTRY/EXIT — dst EP 50 and 51

Source: [`../asBLEScanner.c`](../asBLEScanner.c). Normative definition: [`specEntryExit.md`](specEntryExit.md) §4.2–4.3. Sent by tags only. Proximity anchors send a BLE advert that tags pick up, and only the tags report it.

**Proximity anchor address:** the anchor's serial from its BLE advert, which is its Wirepas node address (§0.3). The cloud maps it to the **zone** that contains that anchor (§1.3.0).

#### 1.3.0 Terminology: proximity anchors and zones

- **Proximity anchor.** A **regular anchor** (`deviceRole` 2) that has **proximity advertising** enabled (CBOR key 28). It then sends the BLE proximity advert, which tags listen for.
  - It is not a separate device type or role. Any anchor can be one, and enabling or disabling key 28 changes that remotely, without a reset.
  - The previous system had a dedicated "proximity anchor" role (`deviceRole` 3). That concept has been **removed**. Value 3 stays reserved and unused (§1.1).
- **Zone.** The entry/exit system has **no concept of a door**. A tag enters or exits **through a zone**.
  - In the cloud, an entrance (for example a doorway or a gate) is created as a **zone**. One or more anchors inside that zone have proximity advertising enabled.
  - A proximity report names a proximity anchor. The cloud resolves it to the zone that contains that anchor, and records the entry or exit against that zone.
- **Cloud data model.** The cloud application **shall not** have a "door" entity. It has zones, and anchors assigned to zones. An anchor's proximity-advertising setting (key 28) is a property of the anchor. A zone used for entry/exit is simply a zone that contains at least one proximity anchor.
- **Several proximity anchors in one zone.** When a zone has more than one proximity anchor, a tag passing through may produce several consecutive episodes: the tag starts a new episode when a different anchor becomes strongest (`specEntryExit.md` TAG-34). The cloud resolves each episode to the zone, so these episodes all count for the same zone.
- **Names in other documents.** The firmware and the older design documents still use "door" names, for example `door` / `openDoor` in [`../asBLEScanner.c`](../asBLEScanner.c), `doorAdvertEnabled` (key 28) and "door advert" in [`specEntryExit.md`](specEntryExit.md) and [`cbor-device-cloud-protocol.md`](cbor-device-cloud-protocol.md). These are only names. The bytes on the wire are identical, and this spec uses `proximityAnchor` / `openProximityAnchor`.

#### 1.3.1 Proximity report — dst EP 50

| Offset | Field | Type | Description |
|---|---|---|---|
| 0 | `version` | uint8 | `1` |
| 1 | `type` | uint8 | `0x01` = proximity (entry/exit) |
| 2 | `sequence` | uint8 | +1 per new report, wraps. **Same value on a resend.** |
| 3 | `episode` | uint8 | Episode number, wraps. One episode is one visit to one proximity anchor. |
| 4 | `proximityAnchor` | uint32 | Proximity anchor address |
| 8 | `startAgeS` | uint16 | Seconds from episode start to report build. Saturates at 65535. |
| 10 | `lastAgeS` | uint16 | Seconds from the last sighting of the proximity anchor to report build. Saturates. |
| 12 | `maxRssi` | int8 | Strongest RSSI of the proximity anchor in the episode so far, dBm |
| 13 | `flags` | uint8 | bit 0: episode closed. bit 1: first report since boot. Bits 2–7: 0. |

Total **14 bytes**.

#### 1.3.2 Entry/exit heartbeat — dst EP 51

| Offset | Field | Type | Description |
|---|---|---|---|
| 0 | `version` | uint8 | `1` |
| 1 | `sequence` | uint8 | +1 per heartbeat, wraps |
| 2 | `flags` | uint8 | bit 0: sent because the tag just connected. bit 1: first heartbeat since boot. bit 2: an episode is open. Bits 3–7: 0. |
| 3 | `nextHop` | uint32 | Wirepas next-hop address |
| 7 | `nextHopRssi` | int8 | Normalised RSSI of the next hop (Wirepas `norm_rssi`) |
| 8 | `routeCost` | uint8 | Wirepas route cost |
| 9 | `openProximityAnchor` | uint32 | Proximity anchor address of the open episode, `0` if none |

Total **13 bytes**.

### 1.4 SR SCAN — dst EP 16

Source: [`../as_proximity.c`](../as_proximity.c), structs in [`../inc/as_data.h`](../inc/as_data.h).

An SR tag runs a Wirepas neighbour scan (`startScanNbors`). It keeps the up to 8 strongest nodes heard, sorted by RSSI (strongest first), and sends them at scan end. If no node is heard, nothing is sent.

Header `periodInfo_t` (10 bytes):

| Offset | Field | Type | Description |
|---|---|---|---|
| 0 | `sequence` | uint8 | +1 per SR SCAN sent, starts at 0 on boot, wraps. Always 0 on firmware 1.0.1.4 and earlier (F-3, §2.8). |
| 1 | `type` | uint8 | What the tag was doing in the period that ends with this scan: `0` = stationary, `1` = motion |
| 2 | `duration` | uint32 | Length of that period in seconds (time since the previous scan was requested) |
| 6 | `maxG` | uint16 | On devices that support it, the peak impact (acceleration) in the current period, in mG. No current firmware fills it in, so it is 0 today (F-4, §2.8). |
| 8 | `battery` | uint16 | Battery voltage, mV |

Followed by n = 1–8 entries `nborInfo_t` (10 bytes each, n = (length − 10) / 10):

| Offset | Field | Type | Description |
|---|---|---|---|
| 10 + 10·k | `address` | uint32 | Wirepas address of the node heard |
| 14 + 10·k | `rssi` | int8 | RSSI of the node's Wirepas beacon at the tag, in dBm (signed, for example −72). It is the strongest value heard from that node during the scan, not normalised. The firmware struct calls this field `normRSSI`, a name left over from a previous system. |
| 15 + 10·k | `linkReliability` | uint8 | Always 0 |
| 16 + 10·k | `txPower` | int8 | Sender's beacon TX power, dBm |
| 17 + 10·k | `rxPower` | int8 | Always 0 |
| 18 + 10·k | `lastUpdate` | uint16 | Tag uptime (seconds, low 16 bits) of the last sighting. Only useful relative to the other entries. |

Only nodes that send Wirepas network beacons appear: routers and sinks, not subnodes.

---

## 2. Processing

### 2.1 Ingestion pipeline

1. **Receive** the `PacketReceivedEvent` from MQTT, decode it and drop duplicates (§3.3, GWI-01 … GWI-06).
2. **Dispatch** on destination endpoint: 10 → STATUS, 30 → HR TIMING, 50 → EE report, 51 → EE heartbeat, 16 → SR SCAN. Ignore 2 (CBOR, separate service). Log anything else as unknown.
3. **Validate length** before decoding:

   | Message | Valid length |
   |---|---|
   | STATUS | 21 |
   | HR TIMING | 20–100, (len − 10) % 10 == 0 |
   | EE report | 14, and `version` == 1 |
   | EE heartbeat | 13, and `version` == 1 |
   | SR SCAN | 20–90, (len − 10) % 10 == 0 |

   Reject and count anything else. Do not attempt a partial decode.
4. **Generation time:** `t_gen = rx_time_ms_epoch − travel_time_ms` (§3.3). Use generation time in all later logic, never arrival order. Messages buffered on the device (EE reports) also carry their own ages (§2.5).
5. **Store the raw payload and metadata** unchanged before any processing, so rules can be replayed (CLD-10).
6. **Decode** into typed records and hand them to the per-message processors below.

### 2.2 Device registry

- The key is the **Wirepas source address**.
- Fill `deviceType`, versions and app area ID from the latest STATUS.
- Keep the gateway and sink through which the device last communicated (§3.6).
- **Derive the role and capabilities from `deviceType`** using the table in §0.1. `deviceType` alone fixes the role, because every board has exactly one role. Do not use the source endpoint (F-2, §2.8). Use `deviceRole` only as a cross-check, and only on firmware 1.0.1.5 or later (F-1).
- Until the first STATUS from a device arrives, accept its other messages but mark them "device type unknown".
- Anchors need commissioning data that the firmware does not send: position (x, y, z, floor), the zone it belongs to, and for HR anchors an antenna-delay calibration offset (§2.4.5).

### 2.3 STATUS

| Derived value | Rule |
|---|---|
| Last seen | Update on **any** uplink from the device, not only STATUS |
| Battery | `vbat` mV, converted to % as described in §2.3.1. SR SCAN also carries battery voltage, and more often. |
| Firmware version | Decode `softwareVersion` as `major.minor.maint.dev`. Flag devices below the fleet target. |
| Reboot detected | `sequence` == 0, or `sequence` less than the previous one while the previous one was not near 65535. Record a reboot event. Combined with flag bit 1 of EE messages ("first since boot"), this gives reboot counts. |
| Wirepas role | Decode the byte (§1.1). Alert if an anchor reports subnode, or a tag reports router. |
| App area ID | Check it against `deviceType` (§0.1). A mismatch means the wrong firmware was flashed (for example the first K4W batch shipped with C3W firmware, `0xA20004`). |
| Offline | No uplink at all for 2 × `Heartbeat` + 60 s. The cloud knows the configured `Heartbeat` (key 9). Firmware checks every 10 s, so the real period is up to 10 s longer than configured. |

#### 2.3.1 Battery level (%)

Devices report only a voltage: STATUS `vbat` and SR SCAN `battery`, both in mV. The cloud turns it into a percentage. The tables below are **starting points**. They will be tuned from field data, so keep them as cloud configuration, not code.

**Requirements**

| ID | Requirement |
|---|---|
| BAT-01 | The cloud **shall** convert every battery reading (STATUS `vbat`, SR SCAN `battery`) to a battery level in %, using the curve for the device's battery class (table below), chosen by `deviceType`. |
| BAT-02 | Conversion **shall** use linear interpolation between the points of the curve. Readings above the top point **shall** be 100 %. Readings below the bottom point **shall** be 0 %. |
| BAT-03 | The curves and the low/critical thresholds **shall** be cloud settings per battery class, changeable without a code release. |
| BAT-04 | The cloud **shall** store the raw mV next to the computed %, so the % can be recomputed when a curve changes. |
| BAT-05 | The displayed % **shall** be smoothed: the median of the last 5 readings, or of the readings in the last 24 h if fewer. For primary (non-rechargeable) cells the displayed % **shall not** rise, except when it jumps by ≥ 20 points and stays there for 3 readings. That is taken as a battery replacement and recorded as an event. |
| BAT-06 | The cloud **shall** raise a **low battery** alert at ≤ 20 % and a **critical** alert at ≤ 5 %, both on the smoothed value. |
| BAT-07 | A reading of 0 mV or above 5000 mV **shall** be treated as invalid and ignored. |

**Battery classes**

| Class | Boards | What `vbat` measures |
|---|---|---|
| **A** 3 V lithium coin (Li-MnO₂) | `asMBT02`, `asC10`, `asE9`, `asK4W` | The cell directly. VDD is the battery, read internally by the MCU (`Mcu_voltageGet()`). |
| **B** Li-ion rechargeable | `asC3W` | The cell, through a 1 MΩ / 1 MΩ divider on AIN3. The firmware multiplies the reading by 2 ([`../as_battery.c`](../as_battery.c), [`board/asC3W/board.h`](../../../../board/asC3W/board.h)). VDD comes from an LDO, so this is the real cell voltage, measurable up to 4.8 V. Expect about ±50 mV of error from the high-impedance divider. |
| **C** 3.6 V LS14500 (Li-SOCl₂) | `asAssetTagHRWithRetrieval`, `asAssetTagSRLarge` | The cell directly (VDD = battery) |
| **D** 3.6 V LS14500 pack behind a diode | `asAnchorHR` | VDD after the diode, so the cell voltage minus the diode drop. A fresh pack reads about 3.5 V. |

**Starting curves (mV → %)**

| % | A: 3 V coin | B: Li-ion | C: LS14500 | D: LS14500 + diode |
|---|---|---|---|---|
| 100 | ≥ 3000 | ≥ 4150 | ≥ 3550 | ≥ 3450 |
| 90 | – | 4050 | – | – |
| 80 | 2950 | 3950 | 3500 | 3400 |
| 60 | 2900 | 3850 | 3450 | 3350 |
| 40 | 2800 | 3750 | 3400 | 3300 |
| 20 | 2700 | 3680 | 3300 | 3200 |
| 10 | 2600 | 3600 | 3200 | 3100 |
| 5 | 2500 | 3500 | 3000 | 2900 |
| 0 | ≤ 2200 | ≤ 3300 | ≤ 2800 | ≤ 2700 |

"–" means no point at that level. Interpolate between the points above and below it.

**Notes per class**

- **A, 3 V coin.**
  - The voltage drops slowly from about 3.0 V, then faster after the knee at about 2.8 V.
  - Readings depend on load and temperature. A reading taken just after radio activity, or in the cold, can be 50–100 mV low. That is why smoothing (BAT-05) matters most for this class.
  - The radio stops working reliably somewhere below about 2.2 V, so 0 % is set there.
- **B, Li-ion.**
  - The curve follows a standard 4.2 V Li-ion discharge.
  - While on charge the reading rises to about 4.2–4.3 V. The message has no charging flag. Treat a reading that rises by more than 100 mV between two readings, or any reading above 4200 mV, as **charging**: show "charging" rather than a %, and leave BAT-05's no-rise rule out for this class.
  - 0 % is set at 3.3 V to leave margin before the cell's protection cut-off.
- **C, LS14500 (Li-SOCl₂).**
  - The voltage stays flat at about 3.5–3.6 V for most of the cell's life, then falls quickly near the end.
  - So the % is coarse: it shows "good" for a long time, then drops over a short period. Treat it as a health indication, not a fuel gauge.
  - After storage, a fresh cell can read low for a short time (passivation) and then recover. Smoothing handles this.
  - Later improvement: estimate the charge used from uptime and message counts, and combine that with the voltage.
- **D, AnchorHR.**
  - The same curve as C, shifted down by about 100 mV for the diode.
  - The diode drop depends on load current and temperature. The anchor's load is higher than a tag's (UWB every slot, and the BLE proximity advert when enabled), so check the 100 mV offset against readings from a fresh pack in the field and tune it.
  - Only STATUS reports anchor battery, by default once an hour.

**Reporting rates:** SR tags report battery with every SR SCAN. HR tags and anchors report only in STATUS (key 9, default 3600 s). With the default rate, the 5-reading median of BAT-05 covers about 5 h for HR devices.

### 2.4 HR TIMING

#### 2.4.1 Flatten

Turn each frame into rows: `(reporter, reporterKind, servingAnchor, sequence, t_gen, rss, rse, peerAddress, rst, rssi)`.

- `reporterKind` = anchor if src EP 30, tag if src EP 31. On this endpoint both values are reliable. They should agree with the registry role.
- `servingAnchor` = reporter for anchor reports, or `anchors[0].address` of frame 0 for tag reports.
- For tag frame 0, take `anchors[0]` out as the **motion word** and the **RSSI of S at the tag**. It is not a timing row.

Frames do not need to be put back together, because each frame carries `rss`/`rse`. Track `messageIdxIndicator` only to measure frame loss.

#### 2.4.2 Join

A **ranging event** is one slot of one serving anchor. Its anchor report and its tag reports share `(servingAnchor, sequence)`.

That key alone is not unique over time. `sequence` is 8 bits and the anchor sends one report per slot (about 9.77 s), so it wraps every 256 × 9.77 s ≈ **41.7 min**. Wirepas can also deliver the anchor and tag reports over different paths, in either order, and can hold a packet in the mesh for a long time. A report released late, for example an hour later, carries a `sequence` that a newer slot of the same anchor reuses. If it were joined, it would combine timestamps from two different slots and give a wrong position. The rules below stop that, and keep the cache bounded.

**Join requirements**

| ID | Requirement |
|---|---|
| HRJ-01 | The cloud **shall** keep each decoded HR TIMING report, anchor or tag, in a join cache for `hrJoinRetention`. **Cloud setting, default 15 min.** After that the entry **shall** be removed from the cache. The raw packet remains in long-term storage (§2.7). |
| HRJ-02 | Retention **shall** be measured on the report's generation time `t_gen` (§2.1), not on arrival time. A report whose `t_gen` is already older than `hrJoinRetention` when it arrives **shall not** enter the cache. It is stored raw only and counted as "late HR report". |
| HRJ-03 | The cloud **shall** accept either order of arrival. The join cache **shall** have two parts: an **anchor store** of anchor reports, and a **tag waiting list** of tag reports that have no anchor report yet. Both are keyed by `(servingAnchor, sequence)`. Reports are handled as follows (see the procedure below): <br>**Anchor report arrives:** (1) put it in the anchor store, then (2) look in the tag waiting list for matching tag reports (HRJ-04). Join each match, propagate the result, and remove it from the waiting list. <br>**Tag report arrives:** look in the anchor store for a matching anchor report (HRJ-04 and HRJ-05). If one is found, join and propagate the result at once; the tag report is not cached. If none is found, put the tag report on the tag waiting list, to be joined when its anchor report arrives. |
| HRJ-04 | A tag report and an anchor report **shall** only be joined when all of these hold: (a) the same `servingAnchor`, (b) the same `sequence`, (c) \|`t_gen`(anchor) − `t_gen`(tag)\| ≤ `hrJoinMaxTimeDiff`. **Cloud setting, default 30 s.** In practice the two differ by a few seconds at most. |
| HRJ-05 | If more than one anchor report satisfies HRJ-04 for a tag report, the cloud **shall** join the one with the closest `t_gen` and log the ambiguity. |
| HRJ-06 | An anchor report **shall** stay in the anchor store after a join until its retention ends, because several tags can listen to the same slot. A tag report **shall** leave the tag waiting list as soon as it is joined. |
| HRJ-07 | A tag report still on the tag waiting list when its retention ends **shall** be removed and counted as "HR tag report without anchor report". If possible, keep the proximity fallback (§2.4.3) from it. |
| HRJ-08 | `t_gen` **shall** be computed from the Wirepas travel time. The gateway provides it for every packet (confirmed). If it is missing from a packet anyway, that HR TIMING report **shall not** be joined. Arrival time alone cannot spot a report that was held in the mesh. |
| HRJ-09 | As a safety limit, the cloud **should** cap the cache per serving anchor. Default 200 entries, about 2× the anchor reports in 15 min. When the cap is reached, the entry with the oldest `t_gen` is evicted first, and a counter records each eviction. |

**Join procedure**

```
on ANCHOR report A (after HRJ-02 age check):
    anchorStore.add(A)                                    # key (A.servingAnchor, A.sequence)
    for T in tagWaitingList.get(A.servingAnchor, A.sequence):
        if |A.t_gen - T.t_gen| <= hrJoinMaxTimeDiff:      # HRJ-04
            propagate(join(A, T))                         # §2.4.3 onwards
            tagWaitingList.remove(T)                      # HRJ-06

on TAG report T (after HRJ-02 age check):
    candidates = [A in anchorStore.get(T.servingAnchor, T.sequence)
                  if |A.t_gen - T.t_gen| <= hrJoinMaxTimeDiff]   # HRJ-04
    if candidates:
        A = candidate with the closest t_gen                   # HRJ-05
        propagate(join(A, T))                                  # anchor stays in the store (HRJ-06)
    else:
        tagWaitingList.add(T)                                  # waits for its anchor report

every minute:
    anchorStore.removeOlderThan(now - hrJoinRetention)         # HRJ-01
    tagWaitingList.removeOlderThan(now - hrJoinRetention)      # HRJ-07, count each removal
```

"Propagate" means passing the joined event on to the time-difference calculation (§2.4.3), the quality rules (§2.4.4) and the position solve.

An anchor report usually arrives within seconds of its tag reports. So the tag waiting list is normally short and only holds tag reports for a few seconds. A waiting list that keeps growing points to an anchor whose reports are not reaching the cloud.

Why the time check is enough: the default `hrJoinRetention` (15 min) and `hrJoinMaxTimeDiff` (30 s) are both much shorter than the 41.7 min wrap. So two reports with the same `(servingAnchor, sequence)` and `t_gen` within 30 s always come from the same slot. A stale report released late has an old `t_gen`, because its travel time includes the time it was held. It fails HRJ-04, or never enters the cache (HRJ-02). If the settings are changed, keep `hrJoinRetention` well below 41.7 min.

**After the join**

- Join the neighbour rows on `peerAddress` (neighbour Nᵢ). Only neighbours present in **both** reports give a measurement.
- Anchors report every slot whether or not any tag is listening, so most anchor reports never get a tag partner. They are still useful for anchor health (§2.4.6). At the default retention, the cache holds about 92 anchor reports per anchor.

#### 2.4.3 Compute time differences

All differences are taken **modulo 2³²**, as signed 32-bit, in DW ticks (§1.2.3).

```
Δ_S,i = rst_S,i − rss_S             // at serving anchor S
Δ_T,i = rst_T,i − rss_T             // at the tag
k     = (rse_S − rss_S) / (rse_T − rss_T)   // tag clock → S clock ratio (≈ 1 ± 40 ppm)

TDoA_i = d(Nᵢ,T) − d(S,T) = c · tick · (k · Δ_T,i − Δ_S,i) + d(S,Nᵢ) − bias_S,i
```

How this follows, with c·tick ≈ 4.69 mm: Nᵢ hears RSS after d(S,Nᵢ)/c, waits its own unknown turnaround τᵢ, and sends RST.

- S receives it at `2·d(S,Nᵢ)/c + τᵢ` after its RSS.
- The tag receives it at `d(S,Nᵢ)/c + τᵢ + d(Nᵢ,T)/c − d(S,T)/c` after it received the RSS.

Subtracting the two cancels τᵢ and Nᵢ's clock. RSS and RSE travel the same path from S to the tag, so their spacing gives the tag's clock rate relative to S (`k`) with no distance term. `d(S,Nᵢ)` comes from the commissioned anchor positions. `bias_S,i` is the antenna-delay correction (§2.4.5).

Each neighbour gives one hyperbola with foci S and Nᵢ. A 2-D position needs **≥ 2 TDoAs** (S + 2 neighbours), and **≥ 3** for a robust solve. Solve with weighted least squares or Gauss-Newton, starting from the anchor centroid. With fewer, fall back to proximity: the tag is nearest S, or nearest the strongest-RSSI anchor.

#### 2.4.4 Quality rules

| Condition | Action |
|---|---|
| `rse` == 0 in either report | Without `k`, the error is up to ±40 ppm × 25 ms ≈ ±30 cm. Use `k` = 1 and mark the result low quality, or drop it (cloud setting). |
| `k` outside 1 ± 100 ppm | Drop the event: bad timestamps |
| Δ_S,i or Δ_T,i outside 0–30 ms | Drop that neighbour |
| Residual of a neighbour > threshold after the solve | Drop it as an outlier (NLOS), then solve again. Drop the lowest `losQuality` first ([uwb-los-quality.md](uwb-los-quality.md) §3.5). |
| `losQuality` in the NLOS band | Exclude or down-weight that TDoA ([uwb-los-quality.md](uwb-los-quality.md) §3) |
| `rssi` == 120 | RSSI invalid. Ignore the RSSI but keep the timing. |
| Several stationary reports from the same tag with no motion report between them | The tag has not moved. Solve them together, pooling all TDoAs from all serving anchors with LOS weighting ([uwb-los-quality.md](uwb-los-quality.md) §3). Do not keep only the last report: retries use different serving anchors and add geometry. |

#### 2.4.5 Calibration

**The firmware does no antenna-delay calibration.** All calibration is the cloud's job.

The anchor's `rss`/`rse` are TX timestamps and its `rst` values are RX timestamps, all uncalibrated. Any TX/RX antenna delay therefore shows up as a constant `bias_S,i` per anchor pair. Measure it at commissioning with a tag at a surveyed point and store it per anchor pair. Until it is measured, use 0 and expect a systematic offset of up to tens of centimetres.

The tag's own antenna delay cancels, because it only appears in differences between two of its own RX timestamps.

#### 2.4.6 Other uses of HR TIMING

- **Motion:** the motion word gives the tag's moving/stationary state and the interval between rangings. Use it for activity and utilisation, and to choose the position filter: a Kalman filter while moving, averaging while stationary.
- **Volume:** anchors send every slot (about every 10 s) whether or not a tag is listening. This is intended. Plan ingestion and storage for about 8,800 anchor messages per anchor per day. Raw anchor reports with no matching tag report may be kept for a shorter time than other raw data.
- **Anchor health:** each anchor report lists the neighbours that answered. Track the neighbour set and RSSI per anchor over time. A neighbour that drops out, or a slot with no report, points to an anchor fault or a moved anchor.
- **Stationary updates are rare** (default once per 24 h). The latest stationary position stays valid until a motion report arrives.

### 2.5 ENTRY/EXIT

The cloud owns all entry/exit logic. The tag keeps **no** entry/exit state. It only reports two independent facts:

- **"I was near proximity anchor P"**: proximity reports on EP 50, one episode per visit to a proximity anchor.
- **"I am connected to the network"**: heartbeats on EP 51.

The cloud combines them:
- **Presence** (inside / outside) comes from whether heartbeats arrive.
- **Entries and exits** are the changes in presence.
- **The zone used** is the zone of the proximity anchor in the episode closest in time to the change.

A tag that leaves the site loses its Wirepas connection, so its heartbeats stop. A tag that arrives connects, and sends a heartbeat at once plus any buffered proximity reports.

**Scope note:** entry/exit only works once key 19 is enabled on the tags and key 28 (proximity advertising) on the proximity anchors. Both default to off.

#### 2.5.1 Cloud requirements

Copied from [`specEntryExit.md`](specEntryExit.md) §6 (v0.2), which stays the normative source. If the two documents differ, `specEntryExit.md` applies. The only intended difference is the wording: here the rules use **zone** and **proximity anchor** (§1.3.0) where `specEntryExit.md` says "door".

| ID | Requirement |
|---|---|
| CLD-01 | Each message's **generation time** **shall** be computed as receive time − Wirepas travel time. For proximity reports, sighting times are also adjusted by `startAgeS` / `lastAgeS`. All rules use generation time, not arrival order. |
| CLD-02 | Reports with the same `(tag, sequence)` within 10 minutes **shall** be treated as duplicates. Reports with the same `(tag, episode)` **shall** be merged into one episode. |
| CLD-03 | A tag **shall** become **absent** when no entry/exit heartbeat has been generated for 3 × `eeHeartbeatPeriod` + 30 s. |
| CLD-04 | Any uplink from an absent tag, on any endpoint, **shall** make it **present** again. |
| CLD-05 | **Exit:** when a tag becomes absent, an exit **shall** be recorded at the time of its last heartbeat. Zone = the zone of the proximity anchor of the latest episode whose last sighting is at or after (last heartbeat − 5 minutes), or none. Sightings after the last heartbeat **shall** count, because a leaving tag usually passes the zone after its last heartbeat. |
| CLD-06 | **Entry:** when an absent tag becomes present, an entry **shall** be recorded. Zone = the zone of the proximity anchor of an episode seen from 60 s before to 15 s after the first uplink, or none. The decision **shall** wait 15 s after the first uplink so that buffered reports can arrive. |
| CLD-07 | A report that arrives after its entry or exit has been recorded without a zone **shall** attach its zone to that entry or exit. |
| CLD-08 | If at least X % of a site's tags become absent within the same minute, or a sink or gateway of the site reports down, exits **shall not** be recorded for those tags. Instead the cloud **shall** mark an outage. X is a cloud setting. |
| CLD-09 | Entries where the heartbeat shows a weak next-hop link (`nextHopRssi` below a cloud setting) **shall** be flagged, not filtered. |
| CLD-10 | The cloud **shall** keep raw reports and heartbeats so that rules can be replayed after they change. |

#### 2.5.2 Cloud settings

| Setting | Default | Used by |
|---|---|---|
| Duplicate window | 10 min | CLD-02 |
| Absent timeout | 3 × `eeHeartbeatPeriod` + 30 s. With the default key 20 = 60 s, that is 210 s. Use each tag's configured key 20 value. | CLD-03 |
| Exit zone look-back | 5 min before the last heartbeat | CLD-05 |
| Entry zone window | −60 s … +15 s around the first uplink | CLD-06 |
| Entry decision delay | 15 s after the first uplink | CLD-06 |
| Outage threshold X | Site-specific, % of the site's tags absent in the same minute | CLD-08 |
| Weak-link threshold | `nextHopRssi` value, site-specific | CLD-09 |

#### 2.5.3 State per tag

| State | Content |
|---|---|
| Presence | `present` / `absent`, and the time of the last change |
| Last heartbeat | `t_gen`, `sequence`, `nextHop`, `nextHopRssi`, `routeCost`, `openProximityAnchor` |
| Episodes | Keyed by `(tag, episode)`: proximity anchor, zone, start, lastSeen, maxRssi, closed. Keep at least 10 min of closed episodes for the CLD-05/06 look-ups. |
| Recent report sequences | `(sequence, t_gen)` from the last 10 min, for CLD-02 |
| Pending entry | The first-uplink time while the 15 s CLD-06 wait runs |
| Zoneless events | Entries and exits recorded without a zone in the last few minutes, for CLD-07 |

#### 2.5.4 Proximity report processing (EP 50)

1. **Store raw** (CLD-10).
2. **De-duplicate** (CLD-02): the same `(tag, sequence)` within 10 min is a resend after a failed tracking result. Drop it.
3. **Episode times** (CLD-01): `start = t_gen − startAgeS`, `lastSeen = t_gen − lastAgeS`. An age of 65535 has saturated, so the real time is "at or before" the computed value.
4. **Merge** (CLD-02) on `(tag, episode)`: keep the earliest start, the latest lastSeen and the highest `maxRssi`. Once a report with `flags.bit0` (closed) arrives, the episode is closed.
5. **Episode number reuse:** `episode` is 8-bit and restarts at 0 after a reboot. Treat a report with `flags.bit1` (first since boot), or an `episode` number last seen more than 1 h ago, as a new episode, not a merge.
6. **Late zones** (CLD-07): if the episode falls in the window of an entry or exit already recorded without a zone, attach the episode's zone to it.
7. **Presence** (CLD-04): if the tag is absent, this uplink makes it present (§2.5.6).

Reports can arrive late and out of order. A reconnecting tag sends its buffer oldest first, but mesh delays can still reorder packets. Always work from `t_gen` and the computed episode times, never from arrival order.

#### 2.5.5 Heartbeat processing (EP 51)

1. **Store raw** (CLD-10) and update the last-heartbeat state.
2. **Presence** (CLD-04): if the tag is absent, this uplink makes it present (§2.5.6).
3. **Check** that `flags.bit2` (episode open) and `openProximityAnchor` agree with the cloud's open episode for the tag. A mismatch means reports were lost. Log it.
4. **Weak link** (CLD-09): keep `nextHopRssi` for the entry decision.
5. `flags.bit0` (sent because the tag just connected) marks the first heartbeat after the tag reconnects. Expect it alongside an entry.
6. `nextHop` and `routeCost` show which router the tag is attached to. That is a coarse location, even without a proximity episode.

#### 2.5.6 Presence state machine

```
             any uplink (CLD-04)
   ABSENT ─────────────────────────► PRESENT
     ▲      (pending entry: wait 15 s,   │
     │       then record ENTRY, CLD-06)  │
     │                                   │
     └───────────────────────────────────┘
        no heartbeat for 3×eeHeartbeatPeriod + 30 s (CLD-03)
        → record EXIT at last heartbeat time (CLD-05),
          unless an outage applies (CLD-08)
```

- **Absent check:** run a periodic job (for example every 10 s) that marks tags absent whose last heartbeat `t_gen` is older than the absent timeout.
- **Exit (CLD-05):**
  - Time = the last heartbeat's `t_gen`.
  - Zone = the zone of the proximity anchor of the latest episode with lastSeen **at or after** `lastHeartbeat − 5 min`. If there is none, record the exit without a zone; CLD-07 may fill it in later.
  - Episodes seen **after** the last heartbeat count. A tag on its way out often passes the zone between its last heartbeat and losing coverage (see the example in §2.5.7).
- **Outage (CLD-08):**
  - Before recording exits, count the site's tags that went absent in the same minute.
  - At or above X %, or if a sink/gateway of the site reports down, record one outage for the site instead of the exits. Those tags stay absent, but no exits are recorded for them.
- **Entry (CLD-06):**
  - On the first uplink from an absent tag, mark it present at once and start a 15 s timer.
  - When the timer ends, record the entry at the first uplink's `t_gen`. Zone = the zone of the proximity anchor of an episode whose sightings overlap `[firstUplink − 60 s, firstUplink + 15 s]`. If there is none, record the entry without a zone.
  - Flag the entry if the latest heartbeat's `nextHopRssi` is below the weak-link threshold (CLD-09).
- **First run:** a tag the cloud has never seen starts as `absent`, so its first uplink produces an entry. Decide whether that first entry is reported or hidden (for example as "first commissioning").

#### 2.5.7 Example timeline

Default settings: heartbeat 60 s, absent timeout 210 s.

| Time | Tag does | Cloud does |
|---|---|---|
| 10:00:00 | Walks through zone Z (proximity anchor P). An episode opens and a report is sent. | Episode 7 at P → zone Z, start 10:00:00 |
| 10:00:05 | Leaves coverage. No more uplinks. | – |
| 10:03:20 | – | Last heartbeat was at 09:59:50. 09:59:50 + 210 s = 10:03:20, so the tag is now absent. Exit at 09:59:50, zone Z: episode 7 was last seen at 10:00:00, after the last heartbeat (§2.5.6). |
| 11:30:00 | Comes back through zone Z while still disconnected. The episode is buffered. | – |
| 11:30:04 | Connects. Sends a heartbeat (`flags.bit0`), then the buffered report (`startAgeS` = 4). | First uplink at 11:30:04, so the tag is present. The 15 s wait starts. The report gives an episode at P (zone Z) starting 11:30:00. |
| 11:30:19 | – | Entry at 11:30:04, zone Z (episode at 11:30:00 is inside −60 s … +15 s). |

### 2.6 SR SCAN

1. **Neighbour list:** entries are sorted strongest first. Ignore entries whose address is not a known anchor or router in the registry, and log them for commissioning.
2. **Zone (primary output):** the zone of the strongest known neighbour. Confidence comes from the margin to the second neighbour: with margin ≥ 6 dB it is high, below that it is ambiguous. Report both zones in the ambiguous case.
3. **Distance and position (optional):** convert each neighbour's `rssi` to a distance (§2.6.1). Then take a weighted centroid or a least-squares fit over the known anchor positions. Expect room-level accuracy (several metres).
4. **Activity:** each message closes one period of `duration` seconds, in state `type` (0 stationary, 1 motion). Its time span is `[t_gen − duration, t_gen]`. Add these up for utilisation and dwell reports. Scans that found no neighbour send nothing, so periods can be missing. Treat a missing span as "unknown", not "stationary".
5. **Battery:** update the registry from `battery` (mV) and convert it to % as described in §2.3.1.
6. **Impact:** ignore `maxG` while it is 0. Once a device fills it in, record it as the peak impact of the period and alert when it exceeds a threshold per `deviceType`.
7. **Ordering and loss:** order by `t_gen`. On firmware 1.0.1.5 or later, a gap in `sequence` shows lost messages, and a reset to 0 together with a STATUS reboot shows a reboot rather than loss. On 1.0.1.4 and earlier, `sequence` is always 0 and carries no information. Untracked sends are never duplicated by the device, so no de-duplication is needed.

#### 2.6.1 RSSI to distance

The cloud converts the `rssi` of each SR SCAN neighbour entry (§1.4, dBm) to an estimated distance between the tag and that node with the log-distance path-loss model:

```
distance_m = 10 ^ ((measuredPower − rssi) / (10 · N))

with the defaults  measuredPower = −57 dBm,  N = 2:

distance_m = 10 ^ ((−57 − rssi) / 20)
```

- `measuredPower` is the RSSI expected at **1 m** from the transmitter. Default −57 dBm.
- `N` is the path-loss exponent. Default 2, which is free space.

| `rssi` (dBm) | Distance |
|---|---|
| −51 | 0.5 m |
| −57 | 1 m |
| −63 | 2.0 m |
| −67 | 3.2 m |
| −71 | 5.0 m |
| −77 | 10 m |
| −87 | 31.6 m |
| −97 | 100 m |

Every 20 dB more loss multiplies the distance by 10 (at N = 2). Every 6 dB doubles it.

**Requirements**

| ID | Requirement |
|---|---|
| SRD-01 | The cloud **shall** compute the distance for every neighbour entry with the formula above, using the `rssi` field as it is (signed dBm). |
| SRD-02 | `measuredPower` and `N` **shall** be cloud settings. The defaults are −57 dBm and 2. The cloud **should** allow overriding them per site, and `measuredPower` also per anchor, without a code release. |
| SRD-03 | The result **shall** be limited to `[distanceMin, distanceMax]` (cloud settings, defaults 0.5 m and 100 m). A value above `distanceMax` **shall** be stored as "> distanceMax", and the entry **shall not** be used for position. |
| SRD-04 | The cloud **shall** store `rssi` together with the computed distance, so that distances can be recomputed after the settings change. |
| SRD-05 | When distances are used for position, closer nodes **shall** carry more weight. The default weight for a weighted centroid is 1 / distance². |

**Limits of this model** (the reasons for SRD-02 and SRD-04):

- **N = 2 is free space.** Indoors, walls, racking, people and metal usually give N ≈ 2.5–3.5. With N = 2 the distances will be **underestimated** at longer range. Calibrate N per site by measuring `rssi` at known distances from a few anchors.
- **`measuredPower` depends on the transmitter.** −57 dBm at 1 m assumes the anchors' beacon TX power is the same at every site. The neighbour entry carries the sender's `txPower`. If anchors with different TX power are used, adjust `measuredPower` for each by the difference: `measuredPower_anchor = −57 + (txPower_anchor − txPower_reference)`.
- **RSSI is noisy.** A single reading varies by several dB from fading and body shadowing. ±5 dB is a factor of about 1.8 in distance at N = 2. `rssi` in SR SCAN is already the strongest value seen during the scan, which helps. For a stationary tag, also average distances over several consecutive scans.
- **Use it for ranking and zones first.** The distance is good for ordering neighbours and for deciding the nearest anchor (step 2). Treat the metres as an estimate, not a measurement.

#### 2.6.2 SR position solver (2D multilateration)

This turns one SR SCAN into a 2D position of the tag in a space. RSSI distances (§2.6.1) are only accurate to about **5–10 m**. The solver is therefore built to reject bad anchors and to fall back to simpler estimates, rather than trust a poor fit.

**Inputs from the cloud (out of scope here, listed only)**

| Input | Source | Description |
|---|---|---|
| Anchor address | Anchor registry | Wirepas node address, matching the SR SCAN neighbour `address` |
| Anchor space | Anchor registry | The **space** the anchor is in. A space is a floor. Every anchor has exactly one space. |
| Anchor position `(x, y)` | Anchor registry | In metres, in that space's coordinate system |
| `measuredPower` override | Anchor registry, optional | Per-anchor value for §2.6.1 (SRD-02) |
| Space extent | Space registry, optional | Bounding polygon or box of the space, used by guard G-4 |

All anchors are mounted at the **same height**, so the solution is **2D** (x, y in the space). The height difference between the anchors and a tag adds a small error that is ignored by default. Optional setting `anchorTagHeightDiff` (default 0 m): when set, each distance is first reduced to its horizontal part `d_h = √(max(d² − Δh², 0))`.

##### Step 1: Select the space

1. Drop neighbour entries whose address is not a registered anchor with a position (log them, step 1 of §2.6).
2. **Reference anchor** = the remaining entry with the highest `rssi`. The SR SCAN list is already sorted strongest first, so this is the first registered entry.
3. **Tag space** = the space of the reference anchor.
4. Keep only the anchors in the tag space. Drop the anchors of other spaces (other floors) and record them as "other space".
5. **Ambiguous space guard:** if an anchor of another space is within `spaceAmbiguityDb` (default 3 dB) of the reference anchor, mark the result "space ambiguous". If the tag's previous solved space is one of the two candidates and is less than `spaceHoldTime` (default 5 min) old, keep the previous space. This stops a tag near a stairwell from flipping between floors on every scan.

##### Step 2: Prepare the measurements

For every anchor kept in step 1, compute `dᵢ` (§2.6.1, limited by SRD-03) and drop entries above `distanceMax`. This gives n anchors `aᵢ = (xᵢ, yᵢ)` with distances `dᵢ`.

- **Weight:** RSSI distance errors grow with distance (the error is multiplicative), so use `σᵢ = σ_rel · dᵢ` with `σ_rel` = 0.5 by default, and weight `wᵢ = 1 / σᵢ²`. This matches SRD-05 (1/d²).

##### Step 3: Choose the method by anchor count

| Anchors n | Method | Result |
|---|---|---|
| 1 | **Proximity** | Position = the anchor's position. Accuracy = max(`d₁`, `accuracyFloor`). |
| 2 | **Two-anchor interpolation** | `p = a₁ + (a₂ − a₁) · d₁ / (d₁ + d₂)`, the point between the anchors, weighted by distance. Accuracy = max(half the anchor spacing, `accuracyFloor`). |
| ≥ 3 | **Multilateration** (step 4), with the guards in step 5 | Solved position |

##### Step 4: Multilateration solver (iterative)

Weighted non-linear least squares, solved with **Levenberg–Marquardt** (a damped Gauss–Newton). The solver minimises

```
F(p) = Σᵢ wᵢ · rᵢ(p)²      with  rᵢ(p) = ‖p − aᵢ‖ − dᵢ
```

Procedure:

```
p   = weighted centroid of the aᵢ with weights 1/dᵢ²      # initial guess
λ   = 0.01                                                # damping
for iter in 1 .. maxIterations (default 20):
    for each anchor i:
        vᵢ  = p − aᵢ ;  ρᵢ = max(‖vᵢ‖, 0.1 m)               # avoid division by zero
        rᵢ  = ρᵢ − dᵢ
        Jᵢ  = vᵢ / ρᵢ                                     # 1×2 row: unit vector anchor→tag
    H = Σ wᵢ Jᵢᵀ Jᵢ          (2×2)
    g = Σ wᵢ Jᵢᵀ rᵢ          (2×1)
    Δ = −(H + λ·diag(H))⁻¹ g                              # 2×2 solve, closed form
    if F(p + Δ) < F(p):  p = p + Δ ;  λ = λ / 10            # accept, trust more
    else:                λ = λ · 10                       # reject, damp more
    if ‖Δ‖ < 0.01 m: break                                # converged
```

Outputs of the solve:
- position `p`
- residuals `rᵢ`
- `RMS = √(Σ wᵢ rᵢ² / Σ wᵢ)`
- `H`, used for the geometry check in G-3

The 2×2 system is solved in closed form, and n ≤ 8, so one solve costs microseconds.

##### Step 5: Guards (outlier rejection and sanity checks)

| ID | Guard | Rule | Action |
|---|---|---|---|
| G-1 | **Bad anchor rejection** | After a solve, find the anchor with the largest normalised residual `|rᵢ| / σᵢ`. If it is above `outlierThreshold` (default 2.0, so the residual exceeds 100 % of that anchor's own distance at `σ_rel` = 0.5) and more than 3 anchors are in use, remove it and solve again from step 4. Repeat until no anchor exceeds the threshold, or 3 anchors remain. | The rejected anchors are recorded with the result. |
| G-2 | **Reference anchor check** | The reference anchor (strongest) is the most reliable measurement. The solution must lie within `d_ref + referenceMargin` (default 5 m) of it. | If it does not, fall back to a 1/d² **weighted centroid** and mark the result low quality. |
| G-3 | **Geometry check** | If the anchors in use are almost on one line (for example along a corridor), the solve is unreliable at right angles to that line. Detect it from the condition number of `H`: the ratio of its two eigenvalues, with default limit 50. | Fall back to the weighted centroid, mark the result low quality. |
| G-4 | **Inside the space** | The solution must lie inside the space extent, or, if no extent is known, inside the bounding box of the anchors in use expanded by `boundsMargin` (default 10 m). | Pull the point to the nearest point inside, and mark the result low quality. |
| G-5 | **Convergence** | The solver must converge within `maxIterations`, and the result must be finite. | Fall back to the weighted centroid. |

Optional alternative to G-1: with n ≤ 8, the cloud can also solve every subset of 3 or more anchors (at most 219 small solves) and keep the subset whose RMS is lowest, using as many anchors as possible. This costs more CPU for little gain, so use it only if G-1 proves insufficient in the field.

##### Step 6: Result

| Field | Description |
|---|---|
| `space` | Tag space (step 1), plus the flag "space ambiguous" if set |
| `x`, `y` | Position in metres, in the space coordinate system |
| `method` | `proximity`, `two-anchor`, `centroid` (fallback) or `multilateration` |
| `accuracy_m` | Estimated accuracy = max(RMS of the final solve, `accuracyFloor`). Default `accuracyFloor` = 5 m, the best that RSSI ranging can claim. For proximity and two-anchor, see step 3. |
| `quality` | `high`: multilateration with ≥ 4 anchors and no guard fired. `medium`: multilateration with 3 anchors, or one anchor rejected by G-1. `low`: any fallback or G-2 to G-5 fired. |
| `anchorsUsed`, `anchorsRejected`, `anchorsOtherSpace` | For diagnostics and tuning |
| `t_gen`, `type` | From the SR SCAN (motion state of the period) |

##### Step 7: Smoothing over time (optional)

While the tag is stationary (SR SCAN `type` = 0), average consecutive positions in the same space, weighted by 1/accuracy². This narrows the error over time. Reset the average when a scan reports motion (`type` = 1) or the space changes.

**Settings** (all cloud settings, defaults shown):

| Setting | Default | Used in |
|---|---|---|
| `spaceAmbiguityDb` | 3 dB | Step 1 |
| `spaceHoldTime` | 5 min | Step 1 |
| `anchorTagHeightDiff` | 0 m | Inputs |
| `σ_rel` | 0.5 | Step 2 |
| `maxIterations` | 20 | Step 4 |
| `outlierThreshold` | 2.0 | G-1 |
| `referenceMargin` | 5 m | G-2 |
| Condition number limit | 50 | G-3 |
| `boundsMargin` | 10 m | G-4 |
| `accuracyFloor` | 5 m | Steps 3, 6 |

### 2.7 Data to keep

| Store | Content | Retention |
|---|---|---|
| Raw uplink | Payload + all gateway metadata | Long (replay, CLD-10) |
| Device registry | Address, type, role, versions, area ID, battery, last seen, commissioning data | Permanent |
| HR join cache | Decoded anchor and tag HR TIMING reports (§2.4.2) | `hrJoinRetention`, default 15 min |
| Positions | Tag, time, x/y/floor, quality, source (HR/SR) | Per product requirement |
| Episodes and entry/exit events | Per §2.5 | Per product requirement |
| Activity periods | Tag, start, end, state | Per product requirement |

### 2.8 Firmware issues the cloud must handle

Status: **Fixed** = fixed in firmware 1.0.1.5, but devices still on 1.0.1.4 or earlier keep the old behaviour, so the cloud must handle both. **Accepted** = by design. It will not change, and the cloud handles it as described.

| # | Behaviour | Status | Cloud handling | Where |
|---|---|---|---|---|
| F-1 | STATUS `deviceRole` was 2 (anchor) for `deviceType` 37 and 38, which are tags | Fixed | Derive the role from `deviceType`. That works on all firmware versions. | [`../as_status.c`](../as_status.c) role switch |
| F-2 | The source endpoint follows the board's history, not its current class. STATUS uses src EP 10 (the SR value) for AnchorHR (36) and AssetTagHRWithRetrieval (37). ENTRY/EXIT uses src EP 10 for 37. Only K4W and C3W use 31 on STATUS and ENTRY/EXIT. HR TIMING always uses 30 (anchor) or 31 (tag). | Accepted | Do not use the source endpoint for device class or role on STATUS, ENTRY/EXIT or SR SCAN. Dispatch on destination endpoint, and take the class from `deviceType`. | [`../as_status.c`](../as_status.c), [`../asBLEScanner.c`](../asBLEScanner.c) `EE_ENDPOINT_SRC` |
| F-3 | SR SCAN `sequence` was always 0 (local variable reset on every scan) | Fixed (now `static`) | Use the sequence only for messages from fixed firmware (§2.6) | [`../as_proximity.c`](../as_proximity.c) `scanend_cb` |
| F-4 | SR SCAN `maxG` is the peak impact in the current period on devices that support it. No current firmware fills it in (`asProximitySetMaxG()` is never called), so it is 0. | Accepted | Treat 0 as "not reported" (§2.6) | [`../as_proximity.c`](../as_proximity.c) |
| F-5 | SR SCAN `linkReliability` and `rxPower` are always 0. `lastUpdate` is truncated tag uptime. | Accepted | Ignore `linkReliability` and `rxPower`. Use `lastUpdate` only relative to the other entries. | [`../as_proximity.c`](../as_proximity.c) |
| F-6 | HR TIMING `rssi` = 120 when the DW3000 RSSI estimate failed (INT16_MIN + 120 truncated to 8 bits) | Accepted | Treat 120 as invalid | [`../uwb/as_uwb.c`](../uwb/as_uwb.c) `rx_ok_cb` |
| F-7 | HR TIMING `losQuality` was always 0 | Fixed (filled from DW3000 diagnostics) | Treat 0 as "not available" (§1.2.2) | [`../uwb/as_uwb.c`](../uwb/as_uwb.c) `dw3000_read_los` |
| F-8 | The motion word adds the elapsed seconds to `0x8000` instead of ORing, so ≥ 32768 s overflows into bit 16 | Accepted | Decode as `word − 0x8000` | [`../uwb/as_ranging.c`](../uwb/as_ranging.c) |
| F-9 | STATUS and SR SCAN have no version field | Accepted | Detect format changes by payload length only. Any future change to these two messages must change their length. | [`../inc/as_types.h`](../inc/as_types.h), [`../inc/as_data.h`](../inc/as_data.h) |

---

## 3. Gateway communication

All uplink data in this spec reaches the cloud through Wirepas gateways. The gateway↔backend interface is defined by Wirepas: [`wirepas/backend-apis/gateway_to_backend`](https://github.com/wirepas/backend-apis/tree/master/gateway_to_backend) (README v1.1A, `.proto` files in `protocol_buffers_files/`). This section gives the parts the cloud needs. The Wirepas documents remain the reference.

### 3.1 Transport

| Item | Value |
|---|---|
| Transport | MQTT. Each gateway is an MQTT client of the cloud's broker. |
| Encoding | Every MQTT payload is a protobuf `GenericMessage` (package `wirepas.proto.gateway_api`). Its `wirepas` field is a `WirepasMessage`, and exactly one of the `WirepasMessage` fields is set, which gives the message type. |
| Device data | `WirepasMessage.packet_received_event` (field 8) = `PacketReceivedEvent`. Its `payload` is the device message from §1. |
| Gateway status | `WirepasMessage.status_event` (field 1) = `StatusEvent` |
| Gateway ping | `WirepasMessage.get_gateway_info_req` / `get_gateway_info_resp` (fields 15 / 16) |
| Gateway clock | Every gateway has a real-time clock that is synchronised and correct (confirmed). All gateway timestamps are therefore treated as true UTC. |
| MQTT keep-alive | The Wirepas README recommends 60 s. The gateways **shall** be configured with it, because the offline detection in §3.4 depends on it. |

### 3.2 MQTT topics used

| Topic | Direction | Content | Used for |
|---|---|---|---|
| `gw-event/received_data/<gw-id>/<sink-id>/<net_id>/<src_ep>/<dst_ep>` | Gateway → Cloud | `PacketReceivedEvent`, published with MQTT QoS 1 | All device messages in §1 |
| `gw-event/status/<gw-id>` | Gateway → Cloud | `StatusEvent`, **retained**, and also registered as the gateway's MQTT **Last Will** | Gateway online/offline, sink list and sink state (§3.4) |
| `gw-request/get_gw_info/<gw-id>` | Cloud → Gateway | `GetGwInfoReq` | Optional ping (§3.4.3) |
| `gw-response/get_gw_info/<gw-id>` | Gateway → Cloud | `GetGwInfoResp` | Ping answer, gateway clock check |
| `gw-response/get_configs/<gw-id>` | Gateway → Cloud | `GetConfigsResp`. With `req_id` = 0 it is unsolicited: a sink was added or removed. | Sink list changes |
| `gw-response/set_config/<gw-id>/<sink-id>` | Gateway → Cloud | `SetConfigResp`. With `req_id` = 0 it is unsolicited: the sink changed state, for example it rebooted. | Sink state changes |

Subscriptions:
- `gw-event/received_data/+/+/<net_id>/+/+` for each site network. Then dispatch on destination endpoint (§2.1). Packets with dst EP 2 (CBOR responses) go to the configuration service, which is out of scope here.
- `gw-event/status/+`
- `gw-response/+/+` and `gw-response/+/+/+`, for the ping and the unsolicited config/sink responses.

The topic carries the endpoints, but the cloud **shall** use the fields inside `PacketReceivedEvent` as the authoritative values. The topic is for broker-side filtering only.

### 3.3 Packet received event

`PacketReceivedEvent` (`data_message.proto`) and how this spec uses each field:

| # | Field | Type | Use in this spec |
|---|---|---|---|
| 1 | `header.gw_id` | string | Gateway that received the packet. Used for the gateway registry and site. |
| 1 | `header.sink_id` | string, optional | Sink on that gateway (`sink0`, `sink1` …) |
| 1 | `header.event_id` | uint64 | Random 64-bit ID. **Duplicate filter** (GWI-02). |
| 1 | `header.time_ms_epoch` | uint64, optional | Event creation time on the gateway. Diagnostic only. |
| 2 | `source_address` | uint32 | **Device address** (§0.3). Registry key. |
| 3 | `destination_address` | uint32 | Sink address. Not used. |
| 4 | `source_endpoint` | uint32 | Src EP (§0.2). Not used for dispatch (F-2). |
| 5 | `destination_endpoint` | uint32 | **Dispatch key** (§2.1) |
| 6 | `travel_time_ms` | uint32 | Time from the device to the sink, in ms. Used for `t_gen`. |
| 7 | `rx_time_ms_epoch` | uint64 | Time the gateway received the packet, in UTC ms. Used for `t_gen`. |
| 8 | `qos` | uint32 | Wirepas QoS. All messages in this spec use normal QoS. Not used. |
| 9 | `payload` | bytes, optional | **The device message (§1).** Required by this cloud (GWI-03). |
| 10 | `payload_size` | uint32, optional | Cross-check against `payload` length |
| 11 | `hop_count` | uint32, optional | Diagnostic: mesh depth of the device |
| 12 | `network_address` | uint64, optional | Wirepas network. Identifies the site network together with `<net_id>` in the topic. |

**Generation time** (used throughout §2):

```
t_gen = rx_time_ms_epoch − travel_time_ms        (UTC, ms)
```

This is the `t_gen` of §2.1 step 4, CLD-01 and HRJ-08. The gateway clocks are synchronised, so `t_gen` values from different gateways can be compared directly. That matters for HR joins and entry/exit, where the anchor and the tag may report through different gateways.

**Ingestion requirements**

| ID | Requirement |
|---|---|
| GWI-01 | The cloud **shall** decode each `received_data` MQTT message as `GenericMessage`, check that `wirepas.packet_received_event` is set, and reject anything else on that topic, counting it as malformed. |
| GWI-02 | The cloud **shall** drop duplicates on `(header.gw_id, header.event_id)` within 10 min. Received-data events are published with MQTT QoS 1, so the broker can deliver one event more than once. This is separate from the device-level duplicate checks (CLD-02). |
| GWI-03 | A packet without `payload` **shall** be stored as metadata and counted, but not processed. The gateways **shall** be configured to include the payload. |
| GWI-04 | If `payload_size` is present and differs from the length of `payload`, the packet **shall** be rejected as malformed. |
| GWI-05 | The cloud **shall** compute `t_gen` as above for every packet. It **shall** log as a clock warning, but still process, any packet whose `rx_time_ms_epoch` is more than 60 s ahead of the cloud's time. |
| GWI-06 | The raw `PacketReceivedEvent` **shall** be stored together with the gateway and sink ID (§2.7 "Raw uplink", CLD-10). |

### 3.4 Gateway online/offline

The cloud only needs one fact per gateway: **online** or **offline**. Per sink, it also needs whether the sink is up, because CLD-08 depends on it.

#### 3.4.1 StatusEvent

`StatusEvent` (`config_message.proto`):

| # | Field | Type | Use |
|---|---|---|---|
| 1 | `header` | EventHeader | `gw_id`, `event_id`, `time_ms_epoch` |
| 2 | `version` | uint32 | Gateway protobuf API version. Logged. |
| 3 | `state` | `OnOffState` | `ON` (1) = online, `OFF` (2) = offline. The README says ONLINE/OFFLINE, but the values on the wire are `ON`/`OFF`. |
| 4 | `configs` | repeated `SinkReadConfig` | One entry per sink: `sink_id`, `node_address`, `network_address`, `network_channel`, **`sink_state`** (`ON`/`OFF`), `firmware_version` … |
| 5, 6 | `gw_model`, `gw_version` | string, optional | Registry and inventory |

How the gateway publishes it, as the Wirepas API requires:

1. When it connects to the broker, it publishes `state = ON`, **retained**.
2. It registers the same message with `state = OFF` as its MQTT **Last Will**.
3. If the gateway disconnects, crashes, or loses its network, the broker stops hearing its keep-alive. After 1.5 × keep-alive (90 s at 60 s), the broker publishes the Last Will, so `OFF` is delivered and retained.
4. It publishes a new `StatusEvent` whenever its configuration changes, for example a sink is added or a sink setting changes.

Because the message is retained, a cloud service that subscribes, or restarts, gets every gateway's latest state at once.

#### 3.4.2 Rules

| ID | Requirement |
|---|---|
| GWS-01 | The cloud **shall** keep a gateway registry keyed by `gw_id`: site, state, `stateSince`, model and version, and its sinks (`sink_id`, `node_address`, `network_address`, `sink_state`). |
| GWS-02 | On a `StatusEvent` with `state = ON` the gateway **shall** become **online**. On `state = OFF` it **shall** become **offline**. The registry **shall** be refreshed from `configs` on every `StatusEvent`. |
| GWS-03 | A sink **shall** count as **down** when its gateway is offline, when its `sink_state` is `OFF`, or when it no longer appears in `configs`. An unsolicited `GetConfigsResp` or `SetConfigResp` (`req_id` = 0) **shall** also update the sink list and `sink_state`. |
| GWS-04 | A gateway going offline, or a sink going down, **shall** be the "sink or gateway reports down" trigger for the outage rule CLD-08. It **shall** also suppress device "offline" alerts (§2.3) for the devices last heard through that gateway, until it is back online. |
| GWS-05 | Gateway state changes **shall** be stored as events (gateway, state, time), and an alert **shall** be raised when a gateway is offline for longer than a cloud setting (default 5 min). |
| GWS-06 | The cloud **shall** keep a **data-silence** check per gateway. A gateway that is online but has delivered no `received_data` for `gwSilenceTimeout` (cloud setting, default 5 min) **shall** be flagged "online, no data". Sites with HR anchors produce traffic about every 10 s per anchor, so silence there is a strong fault signal. |

#### 3.4.3 Is StatusEvent enough? The optional ping

StatusEvent with the Last Will reliably detects the common failures within about 90 s: power loss, network loss, gateway software crash, and broker disconnect. It does **not** detect a gateway whose MQTT connection is still alive but whose data path has stopped (a hung process, or a sink that stopped forwarding). It also never checks the gateway clock, and `t_gen` depends on that clock.

The recommendation is to use StatusEvent as the **primary** online/offline source, and to add two cheap checks:

- **GWS-06 data silence.** It needs no traffic to the gateway, and it catches a dead data path on any site with regular traffic.
- **Optional ping, GWS-07.** Recommended for sites with little traffic (SR-only sites, where tags may report only daily), and as a clock check.

| ID | Requirement |
|---|---|
| GWS-07 | *(Optional, cloud setting `gwPingEnabled`, default on, `gwPingPeriod` default 5 min.)* The cloud **should** send `GetGwInfoReq` on `gw-request/get_gw_info/<gw-id>` to each gateway that is online, every `gwPingPeriod`, with a random 64-bit `req_id`. If no `GetGwInfoResp` with `res = OK` arrives within 30 s, two times in a row, the gateway **shall** be shown as offline ("unresponsive") until the next good response or `StatusEvent ON`. |
| GWS-08 | On each `GetGwInfoResp`, the cloud **should** compare `info.current_time_s_epoch` (UTC seconds) with its own clock. A difference greater than 5 s **shall** raise a gateway clock alert, because `t_gen` (§3.3) relies on the gateway clock. |

The ping costs one small request and response per gateway every 5 min, which is negligible. It does not touch the mesh: the gateway answers it, not the sink.

**Displayed gateway state**

| StatusEvent | Ping (if enabled) | Data silence | Shown as |
|---|---|---|---|
| `OFF` | any | any | **Offline** |
| `ON` | 2 misses | any | **Offline** (unresponsive) |
| `ON` | OK or disabled | > `gwSilenceTimeout` | **Online**, flagged "no data" |
| `ON` | OK or disabled | data flowing | **Online** |

### 3.5 Notes on the Wirepas documents

- `OnOffState` is `ON`/`OFF` in the proto. The README calls the states ONLINE/OFFLINE. Use the proto values.
- The README lists the gateway-info response topic both as `gw-response/get_gw_info/<gw-id>` and as `…/<gw-id>/<sink-id>`. Subscribe to both forms (`gw-response/get_gw_info/#`).
- The README says API version 1 (v1.1A), while the `GatewayInfo.implemented_api_version` comment says the current version is 2. Log `implemented_api_version` per gateway. Nothing in this spec depends on version 2 features.
- `network_address` in `PacketReceivedEvent` is optional. The `<net_id>` topic level is always present. Use `network_address` when it is set, otherwise the topic value.

### 3.6 Last gateway and sink per device

The cloud **shall** record, for every device, the gateway **and** the sink through which it last communicated. This record will be needed later for Wirepas star links (a future feature, out of scope here), for example to send downlink traffic to a device through the right gateway. It is already used by GWS-04, to find the devices behind a gateway that goes offline.

A gateway can have several sinks, and `sink_id` is only unique **within** its gateway (`sink0`, `sink1` …). The record is therefore always the pair `(gw_id, sink_id)`.

| ID | Requirement |
|---|---|
| GWR-01 | The device registry (§2.2) **shall** hold, per device address, `lastGwId`, `lastSinkId`, `lastRouteTime` (the `t_gen` of the packet that set them), plus for diagnostics `lastNetworkAddress` and `lastHopCount`. |
| GWR-02 | The record **shall** be updated from every accepted `PacketReceivedEvent` on any endpoint, after the duplicate check GWI-02. It **shall** use `header.gw_id` and `header.sink_id` as the source. If `header.sink_id` is absent, it **shall** use the `<sink-id>` level of the MQTT topic. |
| GWR-03 | The record **shall** only be updated when the packet's `t_gen` is newer than the stored `lastRouteTime`. Packets arrive out of order (mesh delays, buffered entry/exit reports), and an old packet must not overwrite a newer route. |
| GWR-04 | The cloud **shall** keep a history of route changes: one event per change of `(gw_id, sink_id)` for a device, with the time. This shows devices moving between gateways and supports the later star-link work. |
| GWR-05 | The record **shall** be kept while the gateway is offline. It is the "last known" route, not a claim that the route still works. Use it together with the gateway state (§3.4) when it is needed. |

## 4. Open questions

None at present.

### 4.1 Resolved

| # | Decision |
|---|---|
| Q-3 | Node address = chip unique address on all boards, AnchorHR included. AnchorHR's `asProvisioningInit()` uses the same local provisioning library as the tags. This holds only if the provisioning server, app_setup and Remote API never assign a node address (deployment rule in §0.3). As a safeguard, the cloud should check that each proximity anchor address in an entry/exit report matches the Wirepas source address of a registered anchor, and alert on mismatches. |
| Q-1 | No antenna-delay calibration is done in firmware. The cloud calibrates (§2.4.5). |
| Q-2 | Anchors send HR TIMING every slot (about 10 s) whether or not a tag is listening. This is intended (§2.4.6). |
| Q-4 | STATUS and SR SCAN stay without a version field (F-9). F-1 and F-3 are fixed. F-2 is accepted. |
| – | `asC3W` is always a tag. The C3W anchor build was for testing only. |
