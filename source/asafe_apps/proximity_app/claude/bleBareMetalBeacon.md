# Bare-Metal Eddystone-UID Beacon

Source: [`as_bleBareMetal.c`](../as_bleBareMetal.c), API in [`inc/as_bleBareMetal.h`](../inc/as_bleBareMetal.h)

A BLE beacon that drives the nRF52832 `RADIO` peripheral directly, without the
Wirepas stack or a SoftDevice. It sends a fixed Eddystone-UID advertisement for a
set time, then gives the radio back.

> **The Wirepas stack must be stopped.** When it runs, it owns the RADIO.
> `asBLEBareMetalStart()` checks `lib_state->getStackState()` and refuses to
> start if the stack is running.

---

## 1. Overview

| Property            | Value                                                        |
|---------------------|--------------------------------------------------------------|
| PDU type            | `ADV_NONCONN_IND` (non-connectable, non-scannable)            |
| Address type        | Random (`TxAdd = 1`)                                          |
| PHY                 | BLE 1 Mbit                                                    |
| Channels            | 37 (2402 MHz), 38 (2426 MHz), 39 (2480 MHz) in every event      |
| TX power            | 0 dBm (`RADIO_TX_POWER`)                                      |
| Frame               | Eddystone-UID (frame type `0x00`)                             |
| Advertising interval| `ADV_INTERVAL_US` + random advDelay of 0 to 10 ms (see §5)    |
| Timing source       | DWT cycle counter (64 MHz), busy-wait, no IRQs or timers       |
| Clock               | HFXO kept running for the whole session                       |
| Blocking            | Yes. The call returns only when advertising has finished.     |

---

## 2. Public API

```c
bool asBLEBareMetalStart(uint32_t timeSeconds,
                         uint32_t serialNumber,
                         asMode_e mode,          /* AS_MODE_INVENTORY = 0, AS_MODE_RUN = 1 */
                         uint8_t  deviceType,    /* DEVICE_TYPE_* in as_types.h */
                         asBLEBareMetalDoneCb_f doneCb);
```

- Returns `false` (no advertising, `doneCb` **not** called) if `timeSeconds == 0`
  or the Wirepas stack is running.
- Otherwise it blocks for about `timeSeconds`, calls `doneCb` (if not `NULL`) and
  returns `true`.
- The app scheduler does not run while the call blocks.

---

## 3. Over-the-air packet

### 3.1 Link-layer frame

```
+----------+----------------+------------+-------------+---------+
| Preamble | Access Address | PDU Header | PDU Payload |   CRC   |
|  1 byte  |    4 bytes     |  2 bytes   |  35 bytes   | 3 bytes |
|   0xAA   |   0x8E89BED6   |  0x42 0x23 |             |         |
+----------+----------------+------------+-------------+---------+
                                Total: 45 bytes = 360 us on air at 1 Mbit/s
```

- **Access address** `0x8E89BED6` is the fixed BLE advertising address.
- **CRC**: 24-bit, polynomial `0x00065B`, init `0x555555`. The access address is not covered.
- **Whitening** is on, seeded with the channel index (37/38/39).

### 3.2 PDU header (2 bytes)

| Byte | Value  | Meaning                                               |
|------|--------|-------------------------------------------------------|
| 0    | `0x42` | PDU type `0x2` (ADV_NONCONN_IND) \| TxAdd = 1 (random) |
| 1    | `0x23` | Length = 35 bytes of payload                          |

### 3.3 PDU payload (35 bytes)

| Offset | Len | Field                         | Content                                         |
|--------|-----|-------------------------------|-------------------------------------------------|
| 0      | 6   | **AdvA** (advertiser address) | Device identity, see §3.4                       |
| 6      | 3   | AD: Flags                     | `02 01 04` (BR/EDR not supported)               |
| 9      | 4   | AD: Complete 16-bit UUID list | `03 03 AA FE` (Eddystone, 0xFEAA)               |
| 13     | 22  | AD: Service Data              | Eddystone-UID frame, see §3.5                   |

AdvData uses 29 of the 31 bytes available.

### 3.4 AdvA: device identity

The 6-byte address carries the device identity instead of a real random
address. BLE sends it LSB first, so scanners show the bytes in reverse.

| Byte on air | Content                  |
|-------------|--------------------------|
| 0           | `deviceType`             |
| 1           | `mode`                   |
| 2           | serial bits 7..0 (LSB)   |
| 3           | serial bits 15..8        |
| 4           | serial bits 23..16       |
| 5           | serial bits 31..24 (MSB) |

What a scanner shows: **`[serial MSB..LSB]:[mode]:[deviceType]`**

Example: serial `304327355` (`0x1223AABB`), `AS_MODE_INVENTORY` (0), type 35 (`DEVICE_TYPE_ASAFE_JIG`):

```
On air:          23 00 BB AA 23 12
Scanner shows:   12:23:AA:BB:00:23
```

Device types (from `as_types.h`):

| Value | Hex  | Device                                   |
|-------|------|------------------------------------------|
| 30    | 0x1E | Minew MBT02                              |
| 31    | 0x1F | Minew C10                                |
| 32    | 0x20 | Minew E9                                 |
| 33    | 0x21 | KKM K4W                                  |
| 34    | 0x22 | KKM C3W                                  |
| 35    | 0x23 | A-SAFE Jig                               |
| 36    | 0x24 | A-SAFE Anchor HR                         |
| 37    | 0x25 | A-SAFE Asset Tag HR with Retrieval       |
| 38    | 0x26 | A-SAFE Asset Tag SR Large                |

> The top two bits of a static random address are meant to be `11`. Here the top
> byte is the serial MSB, so the address is not always a valid static random address.
> Most scanners still show it, but some stacks (e.g. iOS) may treat it differently.

### 3.5 Eddystone-UID service data (22 bytes)

| Offset | Len | Value                          | Meaning                                 |
|--------|-----|--------------------------------|-----------------------------------------|
| 0      | 1   | `0x15`                         | AD length (21)                          |
| 1      | 1   | `0x16`                         | AD type: Service Data, 16-bit UUID      |
| 2      | 2   | `AA FE`                        | Eddystone UUID (0xFEAA, little-endian)  |
| 4      | 1   | `0x00`                         | Frame type: UID                         |
| 5      | 1   | `0xEC`                         | Ranging data: TX power at 0 m = -20 dBm |
| 6      | 10  | `0C 17 AF FC 77 8D 36 17 D8 53` | **Namespace**                          |
| 16     | 6   | see below                      | **Instance**                            |

**Namespace**: the first 10 bytes of SHA-1(`www.asafe.com`). It is the same for
every device. Before, it was `D5 47 A3 F9 E5 B5 C0 CC 97 79` (`www.redlore.com`).

**Instance** (6 bytes):

| Byte | Content                                     |
|------|---------------------------------------------|
| 0..1 | Battery voltage in mV, **big-endian**       |
| 2    | Flags                                       |
| 3..5 | Reserved, `00 00 00`                        |

Flags byte:

| Bit | Mask   | Name                        | Set when                              |
|-----|--------|-----------------------------|---------------------------------------|
| 0   | `0x01` | `INSTANCE_FLAG_PROVISIONED` | `Local_provisioning_is_provisioned()` |
| 1-7 | -      | reserved                    | always 0                              |

Example: 3012 mV, provisioned → Instance = `0B C4 01 00 00 00`.

The voltage and flags are read **once**, at start, before the radio and buzzer
load the battery. They do not change during the session.

### 3.6 Full example packet (PDU only)

Serial `0x1223AABB`, INVENTORY, type 35, 3012 mV, provisioned:

```
42 23                                  header (ADV_NONCONN_IND, random, len 35)
23 00 BB AA 23 12                      AdvA
02 01 04                               Flags
03 03 AA FE                            UUID list: Eddystone
15 16 AA FE                            Service data header
00                                     Frame type UID
EC                                     TX power at 0 m (-20 dBm)
0C 17 AF FC 77 8D 36 17 D8 53          Namespace
0B C4 01 00 00 00                      Instance (mV, flags, reserved)
```

---

## 4. Radio setup

`radioInit()` sets the RADIO up once. The CPU does no work during a transmit.

| Register      | Setting                                                    |
|---------------|------------------------------------------------------------|
| `POWER`       | 0 then 1, to clear anything the stack left behind          |
| `MODE`        | `Ble_1Mbit`                                                |
| `MODECNF0`    | Fast ramp-up (40 us)                                       |
| `PCNF0`       | S0 = 1 byte, LENGTH = 8 bits, S1 = 0                       |
| `PCNF1`       | Whitening on, little-endian, BALEN = 3, MAXLEN = 37        |
| `PREFIX0/BASE0` | `0x8E` / `0x89BED6` (access address)                     |
| `CRCCNF`      | 3 bytes, skip address                                      |
| `CRCPOLY/INIT`| `0x00065B` / `0x555555`                                    |
| `PACKETPTR`   | `advPdu` (RAM buffer laid out as `[S0][LENGTH][payload]`)  |
| `SHORTS`      | `READY→START`, `END→DISABLE`                               |

With those shorts, one `TASKS_TXEN` runs the whole transmit:

```
TXEN → (ramp-up) READY → START → (packet) END → DISABLE → DISABLED
```

`radioSendOnChannel()` sets `FREQUENCY` and `DATAWHITEIV`, triggers TXEN and waits
for `EVENTS_DISABLED`. The radio reads `advPdu` by DMA, so `buildAdvPdu()` must
never run while a transmit is in progress.

`radioDeinit()` clears `SHORTS` and power-cycles the RADIO, so the stack gets it
back in its reset state.

---

## 5. Timing

```
 eventStart                                     next eventStart
     |<--------- ADV_INTERVAL_US + advDelay --------->|
     [ch37][ch38][ch39]  ...... busy-wait ......      [ch37][ch38][ch39] ...
      ~0.4 ms each
```

- Each event sends the same packet on 37, 38 and 39, one after the other.
- The next event is timed from the **start** of this one:
  `ADV_INTERVAL_US + randomAdvDelay()`.
- `randomAdvDelay()` builds a 16-bit number from two `NRF_RNG` bytes, modulo
  10000, giving 0 to 9999 us. BLE requires this random delay to avoid repeated
  collisions with other advertisers.
- `waitUntil()` busy-waits on `DWT->CYCCNT` (64 cycles per us). The unsigned
  subtraction handles CYCCNT wrap-around (about every 67 s).
- The session ends when the next step would go past the remaining time
  (`remainingUs`, a 64-bit value from `timeSeconds`).

> **Rate mismatch:** the file header and `as_bleBareMetal.h` say **~3 Hz** (a
> 328.3 ms interval), but the code has `ADV_INTERVAL_US = 100000u`. That gives
> about 105 ms per event, which is **~9.5 Hz**. Change either the constant or the
> comments so they agree.

---

## 6. Heartbeat indicator

The scheduler does not run while the call blocks, so the normal `as_buzzer.c` and
`as_led.c` sequences cannot run. The beacon drives the indicator itself from
inside the busy-wait (`indicatorService()`):

| Build flag   | Indicator            | On time | Period |
|--------------|----------------------|---------|--------|
| `APP_BUZZER` | Buzzer tone          | 50 ms   | 1 s    |
| `APP_LED`    | LED 0 (LED 1 on K4W) | 100 ms  | 1 s    |
| neither      | none                 | -       | -      |

The LED code handles `BOARD_LED_ACTIVE_LOW`. Because the indicator is only
serviced inside `waitUntil()`, its timing can slip by up to one advertising event
(about 1.2 ms of radio time).

---

## 7. Call sequence

```
asBLEBareMetalStart()
 ├─ check timeSeconds > 0 and Wirepas stack stopped   (else return false)
 ├─ getVoltage()        → asBatteryGetMv()
 ├─ getFlags()          → provisioned bit
 ├─ buildAdvPdu()       → fill advPdu[] once
 ├─ cycleCounterInit()  → enable DWT CYCCNT
 ├─ hfxoStart()         → start HF crystal, wait for HFCLKSTARTED
 ├─ radioInit()
 ├─ indicatorStartNow() (if enabled)
 ├─ loop:
 │    ├─ advertisingEvent()  → TX on ch 37, 38, 39
 │    ├─ step = ADV_INTERVAL_US + randomAdvDelay()
 │    ├─ stop if step >= remainingUs
 │    └─ waitUntil(eventStart, step)  (services indicator)
 ├─ indicatorStop()
 ├─ radioDeinit()
 ├─ hfxoStop()
 └─ doneCb()  (if not NULL), return true
```

---

## 8. Decoding on the receiver side

1. Filter for Eddystone-UID frames whose namespace is
   `0C17AFFC778D3617D853`.
2. Take the 6 address bytes as the scanner shows them (`AA:BB:CC:DD:EE:FF`):
   - `AA:BB:CC:DD` → serial number (big-endian)
   - `EE` → mode (0 = INVENTORY, 1 = RUN)
   - `FF` → device type
3. From the Instance: `mV = (inst[0] << 8) | inst[1]`, `provisioned = inst[2] & 0x01`.
4. RSSI at 1 m can be estimated from the TX-power byte: -20 dBm at 0 m, minus about 41 dB.
