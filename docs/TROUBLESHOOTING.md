<!-- SPDX-License-Identifier: MIT / Copyright (c) 2026 Ilia Arestov -->

# M5NanoH2 Plant Pump — Troubleshooting: "boots fine but never joins Zigbee"

## TL;DR

The M5NanoH2 uses an **ESP32-H2 revision v1.2 (ECO5)** chip. **ESP-IDF v5.4.0 has no support for H2 v1.2.** The firmware only booted on it by force, via the `CONFIG_ESP32H2_REV100_DEVELOPMENT` "Preview" flag — but that flag *only* relaxes the bootloader's chip-revision gate; it does **not** perform the v1.2 RF/PHY bring-up (that landed in IDF v5.4.1). The result was an **uncalibrated, deaf 802.15.4 receiver**: the device transmitted beacon requests but heard **zero** beacons on all 16 channels, so it could never find or join any network. **Fix: upgrade ESP-IDF to v5.4.4 and remove `CONFIG_ESP32H2_REV100_DEVELOPMENT`.** RX came alive and the device joined Zigbee2MQTT immediately.

> **Headline takeaway:** If an ESP32-H2 board boots fine but its Zigbee/Thread radio hears **nothing** (`MAC_NO_BEACON` on every channel) and never joins, **check the chip revision.** A v1.2/ECO5 chip on ESP-IDF `< v5.4.1` (forced to boot with `CONFIG_ESP32H2_REV100_DEVELOPMENT`) has an **uncalibrated, deaf receiver**. Upgrade IDF to `>= v5.4.1` and drop the flag. No PHY error is printed — the PHY simply wasn't calibrated for the silicon.

---

## Symptom

- Firmware **boots and runs normally** — no PHY/radio error in the log.
- Device **transmits** beacon requests but **joins no network**, indefinitely.
- Commissioning gives up with `zdo_commissioning: Can't find PAN to join to!`
- Reproducible on **all 16 channels** and independent of the coordinator.

## Root cause

The chip is an **ESP32-H2 v1.2 (ECO5)**, confirmed by:

- ROM string `esp32h2-eco5-20240613`
- Ordering code **ESP32-H2FH4S** — the trailing **`S` denotes revision v1.2**.

**ESP-IDF v5.4.0 does not support H2 v1.2.** The project only ran on the silicon because `CONFIG_ESP32H2_REV100_DEVELOPMENT` was enabled. That option is a *Preview* switch that **only relaxes the bootloader's chip-revision compatibility gate** so the image is allowed to boot. It does **not** apply the v1.2 RF/PHY calibration/bring-up that was added later in **IDF v5.4.1**.

Consequence: the **802.15.4 receiver was never calibrated for the v1.2 silicon and was effectively deaf.** The radio could transmit, but could not correctly receive — so it heard no beacons and could not discover a network to join. No error surfaced because nothing *failed*; the PHY was simply uncalibrated.

Espressif advisory **AR2025-002** documents this. Native H2 v1.2 support ships in **IDF v5.4.1 / v5.3.3 / v5.5+**.

## The fix (steps)

1. **Upgrade ESP-IDF** from **v5.4.0 → v5.4.4** (this pulls the real ECO5 PHY calibration; `libphy` went **310,2 → 324,5**, Jan-2026).
2. **Remove `CONFIG_ESP32H2_REV100_DEVELOPMENT`** from `sdkconfig` / defaults. On **v5.4.1+**, the default revision range boots v1.2 natively — the flag is no longer needed (and keeping it does not enable calibration).
3. Rebuild clean and reflash:
   ```
   idf.py fullclean
   idf.py erase-flash
   idf.py flash
   ```

**Result:** RX came alive; the device **joined Zigbee2MQTT**; the external converter recognized it (`ilia-ae/M5NanoH2-PlantPump`); Home Assistant entities were published; and **HA → device control was verified**.

## How it was diagnosed (ZBOSS trace)

Enabling the ZBOSS debug trace made the deaf receiver unambiguous:

| Trace | Meaning |
|-------|---------|
| `mac_scan.c: active_scan_beacon_found 0` | Zero beacons detected during active scan |
| MAC status **234** = `MAC_NO_BEACON` | MAC layer heard no beacon |
| `nwk_discovery: network_count 0` | No networks discovered |
| `zdo_commissioning: Can't find PAN to join to!` | Nothing to join → commissioning aborts |

Beacon requests **were** being transmitted, but **nothing** was heard back — on **all 16 channels**. That pattern (TX works, RX hears nothing, no PHY error) is the signature of an uncalibrated receiver.

## Red herrings ruled out

Each of these was checked and verified **not** to be the cause:

- **Coordinator channel mismatch** — both were on **channel 11**.
- **Device role** — `ZCZR` + `ROUTER` was correct.
- **Min-join-LQI reject** (Z2M #363) — set to **0**; no change.
- **Secondary channel mask** — not the issue.
- **TC link-key / security** — not the issue.
- **Scan duration** — not the issue.
- **The Z2M external converter** — not the issue.
- **Mac Wi-Fi acting as a jammer** — ruled out: it failed **identically** when the board ran on a charger away from the Mac.

## Secondary: IR RMT channel exhaustion

Surfaced and fixed during bring-up (separate from the join problem):

- **Symptom:** IR init failed with `rmt: no free tx channels`; later boot log shows `IR NEC TX ready`.
- **Cause:** ESP32-H2 has only **2 RMT TX channels of 48 words each**. Both the **WS2812 status LED** and the **IR blaster** requested `mem_block_symbols = 64`. Requesting 64 grabs a **second memory block = a second channel**, so the two peripherals needed **4 TX channels** — more than exist.
- **Fix:** lower **both** to `mem_block_symbols = 48` so each fits in a single channel.

## Known remaining: interview bind timeout (link quality — not firmware)

Zigbee2MQTT `interview_completed` stays **False** because the ZDO **`bind genOnOff` configure step times out** (`bindRsp after 10000ms`) on a marginal/congested link — MAC reports `Data confirm error 233` (no-ack) — while the board sits **point-blank on the Mac's USB** on a busy **channel 11**.

This is a **link-quality** issue, not a firmware defect:

- The device is still **`supported: True`** with **working entities and control**.
- A **normal deployment distance** — board on a charger **~1–2 m** off the host/coordinator — is expected to let the **bind + reporting configuration** complete.
