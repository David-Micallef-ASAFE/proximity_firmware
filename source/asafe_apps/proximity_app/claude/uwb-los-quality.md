# UWB Line-of-Sight Quality — Cloud Interpretation

This document explains how the cloud should read and use the `losQuality` byte in **HR TIMING** messages (dst EP 30). Message layout, the RSS/RST/RSE exchange and the TDoA solve are specified in [device-to-cloud.md](device-to-cloud.md) §1.2 and §2.4. This document builds on them.

## 1. What the value means

Every anchor entry in an HR TIMING frame carries one byte:

| Offset | Field | Type |
|---|---|---|
| 19 + 10·k | `anchors[k].losQuality` | uint8 |

It is the receiver's estimate that the frame arrived over a **direct line-of-sight (LOS)** path rather than a reflected or obstructed **non-line-of-sight (NLOS)** path.

| Value | Meaning |
|---|---|
| `0` | Not available. The diagnostics were invalid, or the firmware is older than this feature (it always sent 0). |
| `1` | Certainly NLOS |
| `2`–`254` | Between the two extremes |
| `255` | Certainly LOS |

Decode to a probability:

```
if q == 0:   pLOS = unknown
else:        pLOS = (q − 1) / 254          // 0.0 = NLOS … 1.0 = LOS
```

### 1.1 Which link each value describes

`losQuality` describes the radio link **into the device that sent the report**, for the frame recorded in that entry.

| Report | Entry | Link described |
|---|---|---|
| Tag (src EP 31) | `anchors[0]` (frame 0) | Serving anchor S → tag. The **worse (lower)** of the RSS and RSE estimates. If the RSE was missed (`rse` = 0), it is the RSS estimate only. |
| Tag (src EP 31) | `anchors[i]`, i ≥ 1 | Neighbour Nᵢ → tag (its RST) |
| Serving anchor (src EP 30) | `anchors[i]` | Neighbour Nᵢ → serving anchor S (its RST) |

Anchors transmit RSS and RSE themselves, so the serving anchor has no LOS value for its own `rss`/`rse`.

### 1.2 How the firmware computes it

The DW3000 reports diagnostics about the channel impulse response (CIR) of every received frame. The firmware combines two standard indicators (Qorvo APS006 Part 3) and keeps the more pessimistic one:

1. **Power difference.** This is total received power minus first-path power, in dB. In LOS most energy arrives in the first path.
   - 6 dB or less: LOS
   - 10 dB or more: NLOS
   - Linear in between
2. **Path index difference.** This is the CIR position of the strongest path minus the position of the first path, in samples of about 1 ns (≈ 30 cm).
   - 3.3 samples or less: LOS
   - 6.0 samples or more: NLOS
   - `P(NLOS) = 0.39178·dI − 1.31719` in between

```
pLOS = 1 − max(P_NLOS_power, P_NLOS_index)
q    = 1 + round(254 · pLOS)
```

The raw metrics are **not** transmitted. Only the combined byte is.

## 2. Why it matters for positioning

UWB timestamps record when the **first path** was detected. In NLOS the direct path is blocked or too weak, so a later reflected path is detected instead. That path is always **longer**, so NLOS adds a **positive** range error of typically 0.3–3 m. Averaging does not remove it, because the error is a bias, not noise.

In the TDoA from [device-to-cloud.md](device-to-cloud.md) §2.4.3:

```
TDoA_i = d(Nᵢ,T) − d(S,T)
```

| NLOS link | Effect on the solve |
|---|---|
| Nᵢ → tag | `TDoA_i` biased **positive**. Only neighbour i is affected. |
| S → tag | `TDoA_i` biased **negative** for **every** i. The whole fix is affected, because S is the reference. |
| Nᵢ → S (anchor report) | `Δ_S,i` no longer matches the commissioned `d(S,Nᵢ)`, so `TDoA_i` is biased. Anchors do not move, so this is normally constant and is partly absorbed by the per-pair `bias_S,i` calibration (§2.4.5). |

## 3. Processing rules

### 3.1 Per-TDoA link quality

Each `TDoA_i` uses three links. Its quality is the worst of them:

```
pLOS_i = min( pLOS(tag.anchors[0]),          // S → tag
              pLOS(tag.anchors[Nᵢ]),         // Nᵢ → tag
              pLOS(anchor.anchors[Nᵢ]) )     // Nᵢ → S
```

Ignore unknown values (`q` = 0) in the `min`. If all three are unknown, use the **default prior** `pLOS = 0.7` (cloud setting), so that older firmware still solves.

### 3.2 Classification bands

| Band | `q` | `pLOS` | Use |
|---|---|---|---|
| LOS | 192–255 | ≥ 0.75 | Use at full weight |
| Uncertain | 65–191 | 0.25–0.75 | Use with reduced weight |
| NLOS | 1–64 | < 0.25 | Exclude if enough other measurements remain (§3.3) |
| Unknown | 0 | — | Use the default prior (§3.1) |

The band limits are cloud settings. Start with the values above and tune them against field data (§5).

### 3.3 Selecting measurements

1. Drop every TDoA in the **NLOS** band, **as long as at least 3 TDoAs remain**.
2. If fewer than 3 would remain, keep the best ones (highest `pLOS_i`) until there are 3. Mark the fix `quality = low`.
3. If the **S → tag** link is NLOS, every TDoA in the event is biased the same way. Solve anyway, but mark the fix `quality = low`. Prefer the previous or smoothed position if it is recent.

### 3.4 Weighting the solve

In the weighted least squares or Gauss-Newton solve, inflate each measurement's variance by its NLOS probability:

```
σ_i² = σ_LOS² + (1 − pLOS_i) · σ_NLOS²
w_i  = 1 / σ_i²
```

Starting values (cloud settings): `σ_LOS = 0.10 m`, `σ_NLOS = 1.0 m`.

### 3.5 Combining with residual outlier rejection

§2.4.4 already drops a neighbour whose residual after the solve is above a threshold. Use LOS quality to decide **which** measurement to drop:

- If several residuals are above the threshold, drop the one with the lowest `pLOS_i` first, then solve again.
- If a measurement is in the LOS band and its residual is large, suspect a different cause: bad calibration, a wrong anchor position, or a timestamp error. Log it.
- NLOS bias is positive, so an NLOS `Nᵢ → tag` link should usually show a **positive** residual on `TDoA_i`. A large negative residual on a link reported as NLOS points to something else.

### 3.6 Smoothing over time

A single-frame estimate is noisy, especially at low signal levels. For tracking, keep a smoothed value per directed link, (tx, rx):

```
pLOS_link ← α · pLOS_new + (1 − α) · pLOS_link        // α = 0.3 (cloud setting)
```

- Use the **current frame** value for per-event selection (§3.3), because a person walking past can block a link for one event only.
- Use the **smoothed** value for map-level decisions (§4).

### 3.7 Proximity fallback

When the solve falls back to proximity (fewer than 2 usable TDoAs, §2.4.3), choose the nearest anchor among links in the **LOS** band first. Use RSSI only to choose between them. A strong NLOS link can be stronger than a weak LOS link to a closer anchor.

## 4. Monitoring and installation checks

Anchor-to-anchor links (`Nᵢ → S` in anchor reports) do not move. Their smoothed `pLOS` should be stable.

| Observation | Likely cause | Action |
|---|---|---|
| Anchor pair smoothed `pLOS` < 0.25 for > 24 h | Anchor mounted behind an obstruction, such as a pillar, racking or a metal enclosure | Raise an installation alert for the pair |
| Anchor pair `pLOS` drops suddenly and stays low | New obstruction, or the anchor was moved | Raise an alert. Recalibrate `bias_S,i` (§2.4.5). |
| One anchor is NLOS to most of its neighbours | Mounting or antenna problem at that anchor | Raise an alert for the anchor |
| Tag → anchor links in one zone are mostly NLOS | Layout problem, not enough anchor coverage | Report for site planning |

## 5. Caveats and tuning

- **Thresholds are generic.** The firmware uses Qorvo's published defaults. They have not yet been tuned for ASAFE sites. Before relying on the bands, collect events from surveyed LOS and NLOS positions and adjust the cloud bands (§3.2). For firmware-side tuning, the raw metrics are in the device debug log (`CL RSSI … dP … dI … LOS …`).
- **Weak signals.** Near the edge of range, both indicators get less reliable and tend to read as NLOS. Treat low-`q` values with low `rssi` (below about −95 dBm, i.e. `rssi` < 25) as *uncertain* rather than *NLOS*.
- **Invalid RSSI.** If `rssi` = 120 (invalid, §2.8 F-6), `losQuality` is 0.
- **Not a distance correction.** `losQuality` says how much to **trust** a measurement. It does not say how large the NLOS error is. Do not try to subtract a bias based on it.
- **Older firmware** sends `0` everywhere. All rules above fall back to the default prior, which gives the same behaviour as before this feature.

## 6. Cloud settings summary

| Setting | Default | Section |
|---|---|---|
| LOS band lower limit (`q`) | 192 | §3.2 |
| NLOS band upper limit (`q`) | 64 | §3.2 |
| Default prior `pLOS` when unknown | 0.7 | §3.1 |
| Minimum TDoAs before dropping NLOS | 3 | §3.3 |
| `σ_LOS` | 0.10 m | §3.4 |
| `σ_NLOS` | 1.0 m | §3.4 |
| Smoothing factor `α` | 0.3 | §3.6 |
| Anchor-pair NLOS alert | `pLOS` < 0.25 for 24 h | §4 |
