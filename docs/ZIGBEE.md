<!--
SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov
-->
# M5NanoH2 Plant Pump — Zigbee endpoint / cluster map & integration

Companion to `docs/DESIGN.md` §3. This document describes the device from the
**coordinator's** point of view (Zigbee2MQTT / ZHA): what endpoints and clusters
it exposes, the custom-cluster attribute table, how to pair it, and how to install
the Zigbee2MQTT external converter. The authoritative firmware is `main/zigbee_device.c`
(classic `esp_zb_*` API, esp-zigbee-lib 1.6.x); everything here is verified against it.

Role: **Router (ZCZR)**, mains-powered, native 802.15.4. Basic-cluster identity
(stamped on EP10): manufacturer name **`ilia-ae`**, model id **`M5NanoH2.PlantPump`**.

## 1. Endpoint / cluster map

| EP | Name | HA device id | Server clusters | Meaning |
|----|------|--------------|-----------------|---------|
| **10** | `pump` | On/Off Output (0x0009) | Basic 0x0000, Identify 0x0003, On/Off 0x0006, **0xFC00 config (custom)**, OTA Upgrade 0x0019 *(client role, optional)* | Main pump on/off. |
| **11** | `auto` | On/Off Output (0x0009) | Identify 0x0003, On/Off 0x0006 | ON = enable interval/moisture auto-watering. |
| **13** | `soil` | Generic sensor (0x0307) | Basic 0x0000, Identify 0x0003, Relative Humidity Measurement **0x0405** | Soil moisture 0–100 %, reported as humidity %. |

> **EP12 (`mode` on/off) has been removed.** The pump driver select is now the
> 3-way `0x0009 pump_mode` attribute in the 0xFC00 config cluster (§2): 0 = relay,
> 1 = transistor, 2 = both (**default**). See "Pump mode" below.

Notes:
- Only EP10 and EP13 carry a **Basic** cluster; EP11 is a bare On/Off endpoint
  (the coordinator identifies the device from EP10's Basic cluster).
- EP10 is built from the ESP on/off-light cluster template, so it also carries
  **Groups (0x0004)** and **Scenes (0x0005)** server clusters; they are unused by
  this firmware and can be ignored.
- **OTA Upgrade (0x0019, client role)** on EP10 is compiled in only when
  `CONFIG_PLANT_PUMP_ENABLE_OTA` is set. Images are pushed by an OTA server / ZHA / Z2M.
- Soil % is transported as **Relative Humidity** because the ZCL has no dedicated soil
  cluster; the firmware sends `soil% × 100` (centi-%RH), i.e. 42 % → MeasuredValue 4200.
  The Z2M `humidity()` extend divides by 100, so it lands back as 42 % with no override.

## 2. Custom config cluster `0xFC00`

**`0xFC00` is a plain (non-manufacturer-specific) custom cluster.** The firmware declares
its attributes with `esp_zb_custom_cluster_add_custom_attr()` and does **not** wrap them in
manufacturer framing — so reads and writes are ordinary ZCL, with **no manufacturer code**.

> Heads-up: `docs/DESIGN.md` §3 and the `PUMP_MANUF_CODE 0x131B` define in
> `zigbee_device.h` describe `0xFC00` as manufacturer-specific. That is stale — the shipped
> firmware exposes it as a plain cluster. `0x131B` survives only as the **OTA** manufacturer
> id. The Zigbee2MQTT converter therefore carries **no** `manufacturerCode` / `mfrOpts`.

All attributes live on **EP10**. Read/write unless noted.

| Attr ID | ZCL type | Access | Z2M entity | Meaning |
|---------|----------|--------|------------|---------|
| 0x0000 | uint16 (0x21) | R/W | `max_runtime_s` | Max pump runtime, safety cap (clamped ≤ 3600 s in firmware) |
| 0x0001 | uint16 (0x21) | R/W | `min_off_time_s` | Min off/cooldown between runs |
| 0x0002 | uint8 (0x20)  | R/W | `dry_threshold_pct` | Start auto-water below this soil % |
| 0x0003 | uint8 (0x20)  | R/W | `wet_threshold_pct` | Stop auto-water above this soil % |
| 0x0004 | uint32 (0x23) | R/W | `auto_interval_s` | Interval between auto-water cycles |
| 0x0005 | uint16 (0x21) | R/W | `auto_duration_s` | Auto-water pulse duration |
| 0x0006 | uint16 (0x21) | R/W | `moist_raw_air` | Dry (air) ADC calibration point |
| 0x0007 | uint16 (0x21) | R/W | `moist_raw_water` | Wet (water) ADC calibration point |
| 0x0008 | uint8 (0x20)  | **R/O** | `status_flags` | Pump status flags bitmask (diagnostic; see `pump_control.h` `PUMP_FLAG_*`) |
| 0x0009 | uint8 (0x20)  | R/W | `pump_mode` | Pump driver select: 0 = relay (G2), 1 = transistor (G1), 2 = both (**default**) |
| 0x000A | uint32 (0x23) | R/W | `ir_nec` | Write `(address << 16) | command` to transmit one NEC IR frame (GPIO3 IR LED) |
| 0x000B | uint16 (0x21) | **R/O** | `evtlog_count` | Number of events stored in the persistent event ring |
| 0x000C | uint16 (0x21) | R/W | `evtlog_select` | Cursor: write index `i` (0 = oldest) to select an event; refreshes 0x000B/0x000D/0x000E (not persisted) |
| 0x000D | uint32 (0x23) | **R/O** | `evtlog_entry` | Packed selected event = `(type << 24) \| (boot << 16) \| arg` |
| 0x000E | uint32 (0x23) | **R/O** | `evtlog_time` | `uptime_s` of the selected event |

Writing a config attribute updates the live setting **and** persists it to NVS, with three
exceptions: `0x0009 pump_mode` is applied via `pump_set_mode` (and persisted); `0x000A ir_nec`
is a **command-style** attribute — writing it transmits one NEC frame on the IR LED and is
**not** persisted; and `0x000C evtlog_select` is a **cursor** — writing it selects an event
from the log and refreshes 0x000B/0x000D/0x000E, but is not itself a stored setting. `0x0008`
is a read-only diagnostic mirror of the pump's `PUMP_FLAG_*` bitmask (maxrun-tripped /
cooldown / dry-run-block / …).

### Pump mode (attr `0x0009`)

Replaces the old EP12 on/off endpoint with a 3-way select:

- **0 = relay** — drive **G2** only (active-LOW). Moisture sensor reads the free **G1**.
- **1 = transistor** — drive **G1** only (active-HIGH). Moisture sensor reads the free **G2**.
- **2 = both** (**default**) — drive **G1 and G2 together**. No Grove pin is free, so the
  moisture sensor is auto-disabled. This lets a pump wired to either path run without
  first choosing a mode. Pick relay-only or transistor-only to free a pin for the sensor.

The Z2M converter exposes this as a `pump_mode` **enum** (`relay` / `transistor` / `both`)
on the `pump` endpoint.

### IR transmitter (attr `0x000A`)

The board's on-board **IR LED on GPIO3** can transmit **NEC** remote codes. Write a
uint32 to `0x000A ir_nec` encoded as `(address << 16) | command` (both bytes of the
address/command as sent) and the firmware emits a single NEC frame. It is fire-and-forget:
the attribute is not stored and reads back the last-written value only for convenience.
The Z2M converter exposes it as an `ir_nec` **number** on the `pump` endpoint, so it is
drivable straight from Home Assistant (e.g. an automation writing the code for a given
appliance).

### Reading the event log (attrs `0x000B`–`0x000E`)

The firmware keeps a bounded, wear-safe **persistent event ring** in a dedicated `evtlog`
NVS partition (see `docs/DESIGN.md` §3 "Event log"). It is dumped to the serial console at
every boot and is readable over Zigbee through a **cursor** on this cluster — you page
through it one event at a time:

1. Read `0x000B evtlog_count` to learn how many events are stored (`i` ranges `0 …
   evtlog_count − 1`, `0` = oldest).
2. **Write** `0x000C evtlog_select = i`. This selects event `i`; the firmware immediately
   refreshes `0x000B`/`0x000D`/`0x000E` so a read-back returns that event.
3. Read `0x000D evtlog_entry` (uint32) and `0x000E evtlog_time` (uint32) for event `i`.

Unpack `evtlog_entry` as **`(type << 24) | (boot << 16) | arg`**:

- `type` = `(entry >> 24) & 0xFF` — event type: `BOOT` (arg = reset reason),
  `PUMP_ON`/`PUMP_OFF` (arg = status flags), `AUTO_START`/`AUTO_STOP`,
  `MODE_CHANGE` (arg = pump mode), `IR_SENT` (arg = NEC command), `FACTORY_RESET`,
  `FAULT` (arg = flags).
- `boot` = `(entry >> 16) & 0xFF` — boot counter (which power cycle logged it).
- `arg` = `entry & 0xFFFF` — the per-type argument above.

`evtlog_time` is the event's **`uptime_s`** (seconds since that boot), not wall-clock — the
board has no RTC. In Z2M the cursor is `evtlog_select` (writable number, `pump` endpoint) and
`evtlog_count` / `evtlog_entry` / `evtlog_time` are read-only diagnostic numbers.

## 3. Entities exposed (via the Z2M converter)

- `state_pump`, `state_auto` — two switches (multiEndpoint On/Off).
- `humidity` — soil moisture %, from EP13.
- Config numbers: `max_runtime_s`, `min_off_time_s`, `dry_threshold_pct`,
  `wet_threshold_pct`, `auto_interval_s`, `auto_duration_s` (category *config*);
  `moist_raw_air`, `moist_raw_water` (category *diagnostic*).
- `pump_mode` — config **enum** (`relay` / `transistor` / `both`), attr `0x0009`.
- `ir_nec` — config **number**, write `(address<<16)|command` to transmit a NEC frame
  (attr `0x000A`).
- `status_flags` — read-only diagnostic number.
- `evtlog_select` — writable number (event-log cursor, attr `0x000C`), plus read-only
  diagnostic numbers `evtlog_count` (`0x000B`), `evtlog_entry` (`0x000D`) and
  `evtlog_time` (`0x000E`). See "Reading the event log" above.
- `identify`.

## 4. Pairing

1. **Enable permit-join** on the coordinator:
   - Zigbee2MQTT: Web UI → *Permit join* (or set `permit_join: true` briefly), or
     via MQTT `zigbee2mqtt/bridge/request/permit_join` `{"time": 254}`.
   - ZHA: *Settings → Devices & Services → ZHA → Add device*.
2. **Power the device.** On first boot it has no network and auto-starts network
   steering — the WS2812 blinks blue (joining). On success it goes dim green
   (joined-idle). If it does not join within ~1 min, power-cycle while permit-join
   is still open.
3. **Interview.** Let the coordinator finish the interview so all three endpoints and
   the custom cluster are discovered. For Z2M, the external converter (§5) must be
   installed **before** the interview for the config entities to appear.

### Re-pair after firmware endpoint/cluster changes

The coordinator caches the device's endpoint/cluster layout from the first interview.
If a firmware update **changes endpoints, clusters, or custom-cluster attributes**
(anything in §1–§2), the cache goes stale and entities will be missing or wrong. In
that case you must **delete and re-pair**:

1. Remove the device from the coordinator:
   - Z2M: device page → *Remove* (or *Force remove*).
   - ZHA: device page → *Delete*.
2. Factory-reset the firmware so it forgets the old network: **long-press the button
   (> 3 s)** — this triggers `esp_zb_factory_reset()` (leaves the network, erases
   `zb_storage`, reboots). The LED turns magenta (config) during the reset.
3. Re-enable permit-join and pair again (§4 steps 1–3).

A plain re-interview (without delete) is enough only for cosmetic converter changes,
not for endpoint/cluster/attribute changes.

## 5. Installing the Zigbee2MQTT external converter

The converter lives at **`docs/zigbee2mqtt/m5nanoh2-plant-pump.js`** in this repo.

1. Copy it into the Z2M data folder: `<z2m-data>/external_converters/m5nanoh2-plant-pump.js`
   (`external_converters/` is a sibling of `configuration.yaml`; create it if missing).
   **Zigbee2MQTT ≥ 2.0 auto-loads** every `.js` in that folder — no `configuration.yaml`
   entry is required. (On older 1.x you would list it under `external_converters:`.)
2. **Restart Zigbee2MQTT.** Check the log for `Loaded external converter` and no parse errors.
3. If the device was **already paired before** the converter was added, either trigger
   *Reconfigure* on the device page, or delete and re-pair (§4) so the entities appear.

Version note: written for **Zigbee2MQTT ≥ 2.0** using `zigbee-herdsman-converters`
`modernExtend` (CommonJS `require` / `module.exports`). It has no `manufacturerCode`
anywhere, matching the plain `0xFC00` firmware cluster.

## 6. ZHA note

ZHA works too, with caveats:

- The **two On/Off switches** (EP10/11) and the **soil humidity sensor** (EP13,
  Relative Humidity 0x0405) are standard ZCL and appear automatically as `switch.*` and
  `sensor.*` entities. Because they are multi-endpoint, ZHA suffixes them per endpoint.
- The **custom `0xFC00` config cluster is not exposed as entities by default** (this
  includes `pump_mode` 0x0009 and `ir_nec` 0x000A). ZHA needs a **zigpy quirk** (custom
  `zhaquirks` device handler) that maps the `0xFC00` attributes (§2) onto
  `Number`/`Select`/`Sensor` entities. Until such a quirk exists you can still read/write
  the raw attributes from the ZHA developer UI: device page → *Manage clusters* →
  *Manufacturer specific / 0xFC00* → *Attributes* (read/write by attribute id, using the
  types in §2) — including writing `pump_mode` or firing an `ir_nec` NEC code by hand.
  No manufacturer code is needed since the cluster is plain.
- Zigbee2MQTT is the recommended path for this device because the external converter
  ships the full entity set out of the box; ZHA is functional but the config cluster is
  raw-attribute-only without a quirk.
