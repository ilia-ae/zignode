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

## 0. Device role: Router or End Device

The firmware builds as either; pick it in `menuconfig` → *Zigbee* → *Zigbee device type*
(`CONFIG_ZB_ZCZR` / `CONFIG_ZB_ZED`). The default is **Router**, because a mains-powered pump
that also extends the mesh is the obvious thing to be.

**Choose End Device if you want Wi-Fi up for long stretches.** One C6 has a single 2.4 GHz
radio shared by Wi-Fi and 802.15.4, and Espressif's coexistence matrix grades Wi-Fi STA
connected with a Zigbee **Router** as *"supported but the performance is unstable"*, and with
an **End Device** as stable. Measured here, on the Router role, with the Wi-Fi window open:

| | |
|---|---|
| Commands **to** the pump (on/off) | all arrived — the safety-critical direction held up |
| Reports **from** the pump | largely lost; the coordinator logged 11 failures in ~30 s |
| Wi-Fi latency to the device | 335 ms average, 1047 ms worst (42 ms best) |

So the radio is shared honestly rather than gracefully: the device can still be *told* what to
do, but it stops being able to *say* anything reliably. That is fine for a few minutes of
maintenance and wrong as a permanent arrangement.

Image size, same firmware, C6: Router 1 179 152 B, **End Device 1 063 296 B** — the End Device
stack is ~116 KB lighter.

### The rule editor is slow on an End Device

Each 0xFC00 attribute write is a round trip, and an End Device collects them from its parent
on the poll interval. Measured with a 5 s poll: consecutive field writes landed **16 s apart**,
so a fifteen-field `rule_write` takes minutes and can time out. That is not a bug in either
layer, it is what a polled device costs.

Practical consequence: on a C6 with the web panel, **edit rules over HTTP** — the same
validation runs on the device, and a full rule is one request. Zigbee remains the right path
for single values (`pump_mode`, a threshold, the master switch) and is the only path on the H2.

### Polling (End Device only)

`CONFIG_PLANT_PUMP_ZED_POLL_MS` (default **60 000**, once a minute) and, in a debug build,
`CONFIG_PLANT_PUMP_ZED_POLL_DEBUG_MS` (default **5 000**, twelve times a minute). The rate can
also be changed live over `0xFC00` attribute `0x0054 zed_poll_s` while tuning — that write is
deliberately **not** persisted, so a reboot returns to the built-in value.

> Polling is **not** command latency here. This firmware never calls `esp_zb_sleep_enable()`,
> so an End Device keeps its receiver on and commands arrive immediately; the poll is how it
> collects anything the parent buffered and how it avoids being aged out. If you ever make it
> sleepy, the poll interval becomes the worst-case delay for "turn the pump off" — and at
> 60 s that would be far too long for a pump.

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
| 0x0002 | uint8 (0x20)  | R/W | `dry_threshold_pct` | *Legacy* — start below this soil % (see note) |
| 0x0003 | uint8 (0x20)  | R/W | `wet_threshold_pct` | *Legacy* — stop above this soil % (see note) |
| 0x0004 | uint32 (0x23) | R/W | `auto_interval_s` | *Legacy* — interval between auto-water cycles |
| 0x0005 | uint16 (0x21) | R/W | `auto_duration_s` | *Legacy* — auto-water pulse duration |
| 0x0006 | uint16 (0x21) | R/W | `moist_raw_air` | Dry (air) ADC calibration point |
| 0x0007 | uint16 (0x21) | R/W | `moist_raw_water` | Wet (water) ADC calibration point |
| 0x0008 | uint8 (0x20)  | **R/O** | `status_flags` | Pump status flags bitmask (diagnostic; see `pump_control.h` `PUMP_FLAG_*`) |
| 0x0009 | uint8 (0x20)  | R/W | `pump_mode` | Pump driver select: 0 = relay (G2), 1 = transistor (G1), 2 = both (**default**) |
| 0x000A | uint32 (0x23) | R/W | `ir_nec` | Write `(address << 16) | command` to transmit one NEC IR frame (GPIO3 IR LED) |
| 0x000B | uint16 (0x21) | **R/O** | `evtlog_count` | Number of events stored in the persistent event ring |
| 0x000C | uint16 (0x21) | R/W | `evtlog_select` | Cursor: write index `i` (0 = oldest) to select an event; refreshes 0x000B/0x000D/0x000E (not persisted) |
| 0x000D | uint32 (0x23) | **R/O** | `evtlog_entry` | Packed selected event = `(type << 24) \| (boot << 16) \| arg` |
| 0x000E | uint32 (0x23) | **R/O** | `evtlog_time` | `uptime_s` of the selected event |

**Watering engine — moisture ingest and diagnostics** (`0x000F` is left as a deliberate gap):

| Attr ID | ZCL type | Access | Z2M entity | Meaning |
|---------|----------|--------|------------|---------|
| 0x0010 | uint8 (0x20) | R/W | `ext_moisture` | Home Assistant writes 0–100 here. **> 100 (send 255) invalidates the source** — send it when your sensor goes unavailable, because 0 reads as bone dry |
| 0x0011 | uint8 (0x20) | **R/O** | `moisture_age_min` | Age of the effective reading in minutes; 255 = nothing usable |
| 0x0012 | uint8 (0x20) | **R/O** | `moisture_effective` | The value the engine would act on right now; 255 = none |
| 0x0013 | uint8 (0x20) | **R/O** | `moisture_source` | 0 = on-board ADC, 1 = HA write, 2 = bound Zigbee sensor |
| 0x0014 | uint8 (0x20) | **R/O** | `engine_state` | `pp_we_state_t`: 0 idle, 1 pulsing, 2 soaking, 3 standing down for a manual run |
| 0x0015 | uint8 (0x20) | **R/O** | `engine_veto` | `pp_we_veto_t` — *why nothing happened*. 7 = moisture stale (the fail-closed refusal) |
| 0x0016 | uint16 (0x21) | **R/O** | `today_run_s` | Automation pump-seconds used today (persisted; a reboot does not refill it) |
| 0x0017 | uint8 (0x20) | **R/O** | `today_runs` | Automation cycles started today (persisted) |

**Watering program — global limits.** These bound every rule, so they are the safety envelope:

| Attr ID | ZCL type | Access | Z2M entity | Meaning |
|---------|----------|--------|------------|---------|
| 0x0020 | uint16 (0x21) | R/W | `daily_budget_s` | Total automatic pump-seconds allowed per day (default 120) |
| 0x0021 | uint8 (0x20) | R/W | `daily_max_runs` | Maximum automatic cycles per day (default 6) |
| 0x0022 | uint16 (0x21) | R/W | `global_min_gap_min` | Minutes between **any** two automatic cycles (default 30) |
| 0x0023 | uint16 (0x21) | R/W | `moist_max_age_min` | A reading older than this is stale (default 180) |
| 0x0024 | uint8 (0x20) | R/W | `active_profile` | 0–3. A rule runs only if its profile bit is set |
| 0x0025 | uint8 (0x20) | R/W | `program_flags` | bit0 `ALLOW_NO_MOISTURE` (**fail-open — off by default**), bit1 `RESUME_CYCLE` |
| 0x0026 | uint16 (0x21) | R/W | `boot_grace_s` | Do nothing for this long after a reboot (default 120) |
| 0x0027 | uint32 (0x23) | **R/O** | `program_serial` | Increments on every accepted program write — poll it to confirm an edit landed. Counts from 0 at boot |

**Rule editor — a cursor over the 8-rule table** (`0x0030`–`0x0042`). Write `rule_select` to
load a slot into a **staging** copy; field writes change staging only, so the engine can never
act on a half-written rule. `rule_valid` refreshes on every field write, so HA sees the
validator's verdict *before* committing.

| Attr ID | ZCL type | Access | Z2M entity | Meaning |
|---------|----------|--------|------------|---------|
| 0x0030 | uint8 (0x20) | R/W | `rule_select` | Which slot (0–7) the fields below refer to; writing it reloads staging |
| 0x0031 | uint8 (0x20) | R/W | `rule_enabled` | Rule on/off |
| 0x0032 | uint8 (0x20) | R/W | `rule_trigger` | 0 disabled, 1 time of day, 2 every N minutes, 3 moisture below, 4 on demand |
| 0x0033 | uint8 (0x20) | R/W | `rule_action` | 0 nothing, 1 single pulse, 2 soak loop |
| 0x0034 | uint8 (0x20) | R/W | `rule_profiles` | Profile bitmask; 15 = always |
| 0x0035 | uint16 (0x21) | R/W | `rule_tod_min` | Local minutes past midnight (needs a clock) |
| 0x0036 | uint8 (0x20) | R/W | `rule_dow_mask` | bit0 = Monday … bit6 = Sunday |
| 0x0037 | uint16 (0x21) | R/W | `rule_every_min` | Period for the every-N-minutes trigger |
| 0x0038 | uint16 (0x21) | R/W | `rule_min_gap_min` | Minimum gap between two runs **of this rule** |
| 0x0039 | uint16 (0x21) | R/W | `rule_budget_s` | This rule's own daily budget (0 = global only) |
| 0x003A | uint8 (0x20) | R/W | `rule_cond_flags` | bit0 moisture below, bit1 time window, bit2 rule min-gap, bit3 rule budget, bit4 require clock, bit5 require a fresh reading |
| 0x003B | uint8 (0x20) | R/W | `rule_moist_below` | Water only below this soil % |
| 0x003C | uint8 (0x20) | R/W | `rule_moist_stop` | Stop a soak loop above this soil %; 100 = no wet target |
| 0x003D | uint16 (0x21) | R/W | `rule_pulse_s` | One pulse length (still clamped by `max_runtime_s`) |
| 0x003E | uint16 (0x21) | R/W | `rule_soak_s` | Wait between soak pulses |
| 0x003F | uint8 (0x20) | R/W | `rule_max_pulses` | Maximum pulses in one soak cycle |
| 0x0040 | uint8 (0x20) | **W/O** | `rule_commit` | 1 = validate + store, 2 = discard the edits, 3 = delete the slot |
| 0x0041 | uint8 (0x20) | **R/O** | `rule_valid` | Validator verdict for the staged rule: 0 = ok, non-zero = would be rejected |
| 0x0042 | uint8 (0x20) | **W/O** | `run_rule_now` | Run rule *i* once now (**every** gate still applies); 255 = abort the running cycle |

Writing a config attribute updates the live setting **and** persists it to NVS, with these
exceptions: `0x0009 pump_mode` is applied via `pump_set_mode` (and persisted); `0x000A ir_nec`
is a **command-style** attribute — writing it transmits one NEC frame on the IR LED and is
**not** persisted; `0x000C evtlog_select` is a **cursor** — writing it selects an event from
the log and refreshes 0x000B/0x000D/0x000E, but is not itself a stored setting; `0x0010
ext_moisture` is a transient reading, not a setting; and the rule fields `0x0031`–`0x003F`
land in staging until `rule_commit`. `0x0008` is a read-only diagnostic mirror of the pump's
`PUMP_FLAG_*` bitmask (maxrun-tripped / cooldown / dry-run-block / …).

The legacy tuning attributes `0x0002`–`0x0005` are **storage only** since firmware v1.1: the
watering engine reads its schedule from the rule table, not from these. They are kept so an
older Home Assistant setup does not break, and rule 0 is seeded from them once on upgrade
(**disabled**, so nothing starts watering by itself after a firmware update).

### Editing a rule in one shot

Doing it attribute-by-attribute is slow and leaves the slot half-edited if a write drops, so
the Z2M converter also accepts a whole rule as JSON on the `rule_write` entity:

```
mosquitto_pub -t 'zigbee2mqtt/Pump ilia.ae/set' -m '{"rule_write":{
  "index":2, "trigger":3, "action":2, "profiles":15,
  "moist_below":30, "moist_stop":45, "cond_flags":33,
  "pulse_s":15, "soak_s":300, "max_pulses":4,
  "min_gap_min":60, "budget_s":120, "enabled":1}}'
```

The converter selects the slot, stages only the fields you listed, **reads `rule_valid` and
refuses to commit if the device rejects the rule**, then commits and reads every field back.
Add `"commit": false` to stage without saving. `docs/home-assistant/plant_pump_program.yaml`
wraps this in `script.plant_pump_write_rule` with proper HA field selectors.

> One converter object per property, deliberately: Zigbee2MQTT skips a converter it has already
> invoked for the same `/set` message, so a single converter covering every key would write only
> the **first** key of a multi-field payload and drop the rest silently.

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
