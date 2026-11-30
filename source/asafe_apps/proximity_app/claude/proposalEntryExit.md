# Entry/Exit Detection – Proposal

> All questions are answered. Requirements, message formats and the settings table are in [`specEntryExit.md`](specEntryExit.md).

## Strategy

The tag does **not** run an entry/exit state machine. It only reports two things:

1. **Proximity reports:** "I am near door anchor X".
2. **Heartbeats:** "I am connected to the network".

The cloud works out entries, exits and the door used, from the timing of these two streams.

The tag knows nothing the cloud cannot know. Whether a tag passing a door went in or out is decided by what happens to its connection around the door sighting:

| Sequence seen by the cloud                         | Meaning                        |
|----------------------------------------------------|--------------------------------|
| Door proximity, then heartbeats continue            | Went in, or walked past inside |
| Door proximity, then heartbeats stop                | Exit through that door         |
| Heartbeats missing, then door proximity (buffered), then heartbeats resume | Entry through that door |

Keeping the logic in the cloud means rules and thresholds can be tuned and replayed against past data without OTAP. It also removes tag/cloud state mismatches and wrong state after a tag reset.

---

# Changes Required

## At the anchor

1. Move the network to a 2 second access cycle. This is network-wide and configured outside this firmware.
2. Add a BLE advert on **door anchors** that does not match the manufacturing beacon. Advertise at 8.1 Hz (interval 123 ms).
   1. Use a different namespace, so it does not mix with manufacturing:
      1. Manufacturing: first 10 bytes of SHA-1(`www.asafe.com`) = `0C 17 AF FC 77 8D 36 17 D8 53`.
      2. Entry/exit: first 10 bytes of SHA-1(`www.asafe.com/proximity`) = `12 1F 7D DE 12 84 E4 DF F9 C9`.
   2. AdvA keeps the bare-metal beacon layout: device type, mode, serial number (`bleBareMetalBeacon.md` §3.4).
   3. Instance bytes:
      1. Byte 0 = advert type: `0x00` reserved, `0x01` entry/exit, `0x02` proximity.
      2. Bytes 1–5 reserved.
   4. A remote setting turns the door advert on or off per anchor. Default off.

## At the tag

### Heartbeat

A **new entry/exit heartbeat**, separate from the existing status message, sent to destination endpoint **51**. The existing status message (endpoint 10) has no next hop or RSSI and stays unchanged.

1. Sent periodically. The period is its own remote setting, default 1 minute.
2. Sent **immediately when the tag becomes connected** (see [Connected](#a5-connected)), so an entry is not delayed until the next scheduled heartbeat.
3. Includes the next hop's address and its RSSI, so the cloud can judge how strong the tag's link is (see A7).

### Scanning

1. Scan with `lib_beacon_rx` for 250 ms every 1 s. That should catch about 2 adverts from a nearby door anchor.
2. Scan while moving **and** while a proximity episode is open. A tag that stops at a door keeps reporting. Power is not a concern.
3. Keep only adverts with the entry/exit namespace and advert type `0x01`.

### Proximity episodes

1. Thresholds are remote settings. Defaults: **enter at −60 dBm**, **leave at −66 dBm** (6 dB below enter).
2. In each 1 s window, use the strongest RSSI seen from each door anchor.
3. An **episode** starts when a door anchor is at or above the enter threshold.
4. An episode ends when that anchor has been below the leave threshold, or not heard, for N consecutive windows (AQ10).
5. Hearing a different door anchor above the enter threshold ends the current episode and starts a new one.
6. No message is sent when an episode ends. The cloud infers the end because the reports stop.

### Proximity reports

1. Send a report **as soon as an episode starts**, then every *report period* while it stays open. The period is a remote setting (AQ11).
2. Each report describes the whole episode so far, so any single report that arrives is enough and a lost report does no harm:

   | Field        | Type   | Notes                                                    |
   |--------------|--------|----------------------------------------------------------|
   | version      | uint8  | format version                                           |
   | type         | uint8  | `0x01` = door proximity                                  |
   | sequence     | uint8  | report sequence number, wraps; for removing duplicates   |
   | episode      | uint8  | episode number, wraps                                    |
   | door         | uint32 | door anchor serial number                                |
   | startAgeS    | uint16 | seconds from episode start to transmission               |
   | lastAgeS     | uint16 | seconds from last sighting to transmission               |
   | maxRssi      | int8   | strongest RSSI in the episode so far                     |
   | flags        | uint8  | bit 0 = first report since boot; others reserved          |

   That is 14 bytes, packed. Destination endpoint **50**.

3. **While disconnected,** reports are not queued one by one. The buffer keeps **one slot per episode**, updated in place: `lastAgeS` and `maxRssi` are refreshed, and the start time stays the same.
4. Ages are computed when the report is transmitted, from uptime timestamps saved in the buffer.

### Delivery

1. Reports are sent with `APP_LIB_DATA_SEND_FLAG_TRACK`.
2. A report stays in a 10-slot buffer until the tracking callback reports `success == true`. On `success == false`, it is sent again.
3. Routers are fixed infrastructure, so reaching the first hop counts as delivered (AQ2).
4. When the buffer is full, the oldest *closed* episode is dropped first (AQ12).

### Fast reconnection (optional)

If a door episode starts while the tag is not connected, ask the stack to scan for a network right away (`lib_state->startScanNbors()`). Then buffered reports and the reconnection heartbeat go out sooner. See the radio note in A2.

## In the cloud

1. **Order by generation time,** not arrival time: receive time − Wirepas travel time − age. With several sinks, messages can arrive in the wrong order.
2. **Present / absent:**
   1. A tag is **absent** after 3 missed heartbeats plus a grace period (about 30 s).
   2. **Any** uplink from an absent tag makes it present again.
3. **Exit:**
   1. Recorded when a tag becomes absent.
   2. The door is that of the last proximity episode whose last sighting is less than 5 minutes before the last heartbeat. With no such episode, the exit has no door.
4. **Entry:**
   1. Recorded when an absent tag becomes present.
   2. The door is that of an episode seen from 1 minute before to 15 seconds after the reconnection heartbeat. With none, the entry has no door.
5. **Late reports:** a report can arrive after the entry or exit it belongs to has already been recorded without a door. The cloud then attaches the door afterwards.
6. **Network outage:** if many tags at a site go silent at the same time, or a sink or gateway reports down, the cloud does not declare exits.
7. **Repeat reports:** reports with the same `(tag, episode)` are merged. Duplicates are found by `sequence`.

---

# Analysis

## A1. How the tag hears a door anchor

- The tag uses the Wirepas BLE scanner `lib_beacon_rx`. Wirepas calls it experimental and unsupported for `SUBNODE_LE`, but it has been tested and works on our stack (AQ1).
- `lib_beacon_rx` only has `startScanner()` / `stopScanner()`. The 250 ms per 1 s window is made by two app scheduler tasks.
- The receive callback runs **in IRQ context**. It only filters on namespace and type, copies the address and RSSI into a small queue, and returns. All other work runs in a scheduler task, as in `source/example_apps/ble_scanner`.
- At a 123 ms interval, a 250 ms window holds about 2 advertising events. Each event goes out on channels 37, 38 and 39, so a scanner listening on one channel catches about one copy per event. That is about 2 samples per window in the best case.

## A2. Radio sharing

The nRF52832 has one 2.4 GHz radio. The Wirepas stack always has priority.

**On the tag:**

1. **Normal stack activity.** The tag listens for its next hop every access cycle and sends uplinks. Each takes a few ms out of a scan window. Harmless at a 2 s access cycle.
2. **Wirepas network or neighbour scans.** These come from the RPE proximity scan, the stack's own route search, and the optional fast reconnection. Each holds the radio for up to about one access cycle, and the tag hears no door adverts during it.
   - One module should own the radio schedule.
   - It never starts a BLE window during a Wirepas scan.
   - It only starts a fast-reconnection scan after the episode is recorded.
3. **Bare-metal manufacturing beacon.** It needs the stack stopped. Entry/exit is off in `AS_MODE_INVENTORY`.
4. **UWB (K4W).** The DW3000 is a separate radio, so there is no RF conflict. The CPU is shared, which is why the BLE callback is kept minimal.

**On the anchor:**

5. **`lib_beacon_tx` vs. router duties.** The stack skips adverts that would overlap its own slots. The real rate will be below 8.1 Hz, mostly under heavy traffic. Measure it on a loaded network.
6. **Channel overlap.** BLE advertising channels 37, 38 and 39 are Wirepas channels 38, 39 and 40. If routers use those as cluster channels, Wirepas traffic and door adverts interfere (AQ17).

## A3. Event delivery

- `APP_LIB_DATA_SEND_FLAG_TRACK` reports when a packet leaves the tag, sent to the next hop or discarded. That counts as delivered (AQ2).
- Wirepas allows at most 16 tracked packets at a time, which is more than the 10 buffer slots. The tracking ID is mapped to a buffer slot.
- `asWirepasSend()` in `as_wirepas.c` hardcodes `APP_LIB_DATA_NO_TRACKING_ID`. It needs a tracked variant.
- If the tracking callback wrongly reports a discard, the report is sent twice. The cloud removes the duplicate with `sequence`.

## A4. Anchor advert

- `as_ble.c` already sets up `lib_beacon_tx` (it is never called, and still uses the Redlore namespace). It is the starting point for the door advert.
- `setBeaconInterval(123)` is above the 100 ms minimum `APP_LIB_BEACON_TX_MIN_INTERVAL`.

## A5. Connected

The tag is **connected** when both are true (AQ7):

1. `lib_state->getRouteInfo()` returns `APP_LIB_STATE_ROUTE_STATE_VALID`.
2. In `lib_state->getNbors()`, the entry for `routeInfo.next_hop` has `last_update` ≤ **6 s** (3 × 2 s access cycle).

If no neighbour entry matches `next_hop`, the tag is not connected.

Uses on the tag:
- Sending the heartbeat as soon as the tag becomes connected.
- Choosing between sending a report now and merging it into its buffer slot.
- Deciding when to start fast reconnection.

This builds on `asWirepasSinkRouteEstablished()`. Confirmed: an LE subnode updates `last_update` every access cycle (AQ13).

## A6. Proximity

- The strongest RSSI per window is used rather than the average, because missed adverts pull an average down.
- Episodes end only after N windows below threshold (AQ10). Without that, one missed window splits an episode in two.
- Scanning continues while an episode is open, even when the tag is stationary. Otherwise a tag that stops at a door would look to the cloud as if it had left proximity.
- Tags that do not move at all and are not in an episode do not scan. A tag carried through a door without its motion sensor triggering (a pallet on a smooth forklift) produces no door report. Its entry or exit then has no door (AQ14).

## A7. False entries

Entry is "absent, then present", so anything that connects a tag that is really outside creates a false entry:

1. **Outside, connected through a wall.**
   1. The tag is outside: a yard, a loading bay, next to an outside wall.
   2. It connects to an indoor router through a door, window, shutter or thin wall.
   3. The heartbeat arrives, and the cloud records an entry, with no door.
2. **Outside, past a door, then connected through a wall.** As case 1, but the tag passed the door anchor from outside within the entry window. The entry gets a real door and looks valid.
3. **Trailer at a dock.** The tag is in range of the dock door anchor and of indoor routers, so it enters with that door. If the trailer leaves, an exit follows.
4. **Coverage hole inside.** The tag misses 3 or more heartbeats in a metal store or cold room, which gives a false exit. When it reconnects, a false entry follows.

Compared with the tag state machine design:
- A tag reset no longer causes a false entry. The tag has no state, and the cloud still considers the tag present.
- Cases 1–3 can be **detected in the cloud**: the heartbeat carries the next hop and its RSSI, so an entry made through a weak link to an indoor router can be flagged or filtered (AQ15).

The wrong door on exit is accepted (AQ8). That case is a tag passing a door inside, then entering a coverage hole within 5 minutes.

## A8. Timing and Wirepas latency

- Wirepas delivery takes seconds; exit decisions take minutes. Latency matters for **ordering**, not for the decisions. The cloud therefore:
  - orders messages by generation time,
  - adds a grace period before declaring absence,
  - attaches doors afterwards when a report arrives late.
- **Exit delay** ≈ 3 × heartbeat period + grace period: about 3.5 minutes at 1 minute, about 6.5 minutes at 2 minutes.
- **Entry delay** ≈ time to reconnect + Wirepas latency, because the heartbeat is sent as soon as the tag connects.
- **Short trips outside:** a tag out for less than about 3 minutes never becomes absent. The cloud only sees a door episode. This is the system's resolution limit.

## A9. Heartbeat

- `heartbeatPeriodSeconds` defaults to 3600 s (`as_storage.c:36`). Entry/exit needs 60 s.
- `as_status.c` checks every 10 s, so heartbeats can be up to 10 s late. The grace period covers this.
- The new heartbeat fields (next hop, RSSI) and the send-on-connect trigger change `as_status.c` and `statusMsg_t`. Backend decoding must follow.
- `STATUS_UPDATE_PERIOD_SECONDS` in `as_status.c` is not used and can be deleted.

## A10. Network load

- Each tag near a door sends one report on entering, then one per report period.
- Tags kept near a door all day (parking spots, staging areas) keep sending:
  - at 10 s, 6 messages per minute per tag;
  - at 30 s, 2 messages per minute per tag.
- Every report describes the whole episode, so a longer period loses only how precisely the cloud knows the last sighting. Exit decisions take minutes, so 30 s is enough (AQ11).

## A11. Smaller points

- **Endpoint 50** is not used in the firmware (in use: 2, 10, 16, 30, 31, 238, 239). The heartbeat uses endpoint 51; the source endpoint is a define (AQ16).
- **Feature switches:** tags get `entryExitEnabled`, anchors get `doorAdvertEnabled`. Both are remote settings via `as_protocol` and off by default. Entry/exit is always off in `AS_MODE_INVENTORY`.
- **Device types:** state which device types get entry/exit (AQ18).

---

# Questions

## Answered questions

| #   | Question | Answer |
|-----|----------|--------|
| AQ1 | Can the tag use the Wirepas neighbour scan instead of BLE? | No. Wirepas beacons are about 1 Hz, too slow. The tag uses `lib_beacon_rx`. It is tested and works, and we accept that Wirepas does not support it in LE mode. |
| AQ2 | Is local tracking enough, given it does not confirm delivery to the sink? | Yes. Routers are fixed infrastructure, so reaching the first hop is very likely to reach the cloud. |
| AQ3 | Where is the anchor address in the advert? | In AdvA, same layout as the bare-metal beacon. |
| AQ4 | Is the 2 s access cycle only for door anchors? | No, it is network-wide and set outside this firmware. |
| AQ5 | How are proximity thresholds defined? | Remote settings. Defaults: enter −60 dBm, leave 6 dB lower (−66 dBm). |
| AQ6 | Is the power cost of scanning a concern? | No. |
| AQ7 | What does "connected" mean? | Route `VALID` **and** next hop's `last_update` ≤ 6 s. See A5. |
| AQ8 | Wrong door on exit after passing a door inside, then losing coverage? | Accepted. |
| AQ9 | Tag state machine, or cloud inference? | Cloud inference. The tag sends proximity reports and heartbeats only. The earlier state machine design is dropped. |
| AQ10 | How many "out" windows end an episode? | 3 windows (3 s), as a setting. |
| AQ11 | Report period while an episode is open? | Setting, default 30 s. |
| AQ12 | Retry limit and buffer-full policy? | Retry until confirmed. When full, drop the oldest closed episode, never the open one. |
| AQ13 | Does an LE subnode refresh next-hop `last_update` every access cycle? | Yes, confirmed. When the tag loses its next hop, `last_update` keeps increasing. The 6 s limit is a setting. |
| AQ14 | Scan when the connection changes, to catch tags that did not move? | Yes, 15 s on each change, as a setting. |
| AQ15 | Flag or filter entries made through a weak link? | Flag only. Decide on filtering after seeing site data. |
| AQ16 | Endpoints? | Reports go to destination 50 and the entry/exit heartbeat to destination 51. The source endpoint is a define from the existing per-device-type method, not a setting. |
| AQ17 | Avoid cluster channels 38–40? | Check the site channel plan. No firmware change. |
| AQ18 | Which device types get entry/exit? | To be decided. Does not block the spec. |
| AQ19 | Fast reconnection in v1? | Yes, behind a setting. |
| AQ20 | Heartbeat 1 or 2 minutes? | 1 minute, on the new entry/exit heartbeat (endpoint 51). The existing status message is unchanged. |
