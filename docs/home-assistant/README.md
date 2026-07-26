<!--
SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov
-->

# Home Assistant integration — M5NanoH2 Plant Pump

Two different ways to water, and you pick one:

| | Where the decision is made | Ship this file | Use it when |
|---|---|---|---|
| **On-device program** (v1.1+) | The pump itself: 8 rules, 4 profiles, daily budgets, soak cycles. Waters correctly with HA switched off. | `plant_pump_program.yaml` (a **package**) | Default choice. HA only writes rules and feeds soil-moisture readings. |
| **HA-driven schedule** (v1.0) | Home Assistant: a blueprint drives the pump switch directly. | `plant_pump_schedule.yaml` (a **blueprint**) | You want the schedule to live in HA, or you need wall-clock times and have not given the device a clock. |

They can coexist: manual and HA commands always outrank the device's own automation, and the
firmware's `max_runtime_s` / cooldown / daily-budget backstops apply to both.

The device has **no real-time clock of its own**, so *time-of-day* rules need either the
ZCL Time cluster from your coordinator or an HA-side schedule; interval, moisture and
on-demand rules need no clock at all (see [`docs/DESIGN.md`](../DESIGN.md) §3).

- `plant_pump_program.yaml` — package: write/delete rules, run a rule now, feed soil
  moisture, set the global limits, and decode `engine_state` / `engine_veto` into readable
  text. Copy to `config/packages/`, edit the two lines marked `EDIT ME`, reload YAML.
- `plant_pump_schedule.yaml` — an automation blueprint (stock HA primitives only, MIT).

The device reaches HA over **Zigbee2MQTT** (or ZHA) using the external converter in
[`docs/zigbee2mqtt/`](../zigbee2mqtt/). Pair the device there first; the blueprint just
drives the entities that converter creates.

---

## 1. Entity mapping (Zigbee endpoint → HA entity)

The firmware presents four endpoints plus a manufacturer-specific config cluster
(`0xFC00`). Zigbee2MQTT exposes them as the entities below. `<dev>` is your device's
friendly name in Z2M (e.g. `plant_pump`); the exact entity id also depends on your Z2M
version and property naming. **The blueprint uses entity *selectors*, so you pick the
real entities from a dropdown — you never hand-type these ids.**

| Zigbee EP | Cluster | Meaning | Z2M property | Typical HA entity |
|-----------|---------|---------|--------------|-------------------|
| **10** | On/Off (0x0006) | Pump on/off | `state_pump` | `switch.<dev>_pump` |
| **11** | On/Off | Auto-water master enable | `state_auto` | `switch.<dev>_auto` |
| **12** | On/Off | Mode (OFF=relay/G2, ON=transistor/G1) | `state_mode` | `switch.<dev>_mode` |
| **13** | Rel. Humidity (0x0405) | Soil moisture % | `humidity_soil` | `sensor.<dev>_soil` |

Config cluster `0xFC00` on EP10, surfaced as HA `number` / `sensor` entities:

| Attr | Meaning | Typical HA entity |
|------|---------|-------------------|
| 0x0000 | `max_runtime_s` (≤3600, default 300) | `number.<dev>_max_runtime_s` |
| 0x0001 | `min_off_time_s` (cooldown) | `number.<dev>_min_off_time_s` |
| 0x0002 | `dry_threshold_pct` (start auto below) | `number.<dev>_dry_threshold_pct` |
| 0x0003 | `wet_threshold_pct` (stop auto above) | `number.<dev>_wet_threshold_pct` |
| 0x0004 | `auto_interval_s` (firmware interval) | `number.<dev>_auto_interval_s` |
| 0x0005 | `auto_duration_s` (firmware pulse len) | `number.<dev>_auto_duration_s` |
| 0x0006 / 0x0007 | ADC air/water calibration | `number.<dev>_moist_raw_air` / `_water` |
| 0x0008 | status flags bitmask (read-only) | `sensor.<dev>_status_flags` |

Firmware Basic-cluster identity (from `main/zigbee_device.c`): manufacturer `ilia-ae`,
model `M5NanoH2.PlantPump`.

The three blueprint threshold inputs (`dry_threshold`, `wet_threshold`, `max_runtime`)
are **plain HA number selectors** — set them to the same values as the firmware's
`number.<dev>_*` entities above so both layers agree. (They are separate values by
design: HA's copy can differ if you want the wall-clock layer to behave differently.)

---

## 2. Install the blueprint

**Prerequisite:** the device is paired and its entities exist in HA (via the Z2M
converter). Confirm you can toggle `switch.<dev>_pump` from *Developer Tools → States*.

**Option A — import from a URL** (once this repo is public):

1. *Settings → Automations & scenes → Blueprints → Import blueprint*.
2. Paste the raw URL of `docs/home-assistant/plant_pump_schedule.yaml`.
3. *Preview* → *Import*.

**Option B — copy the file (self-hosted / private repo):**

1. Copy `plant_pump_schedule.yaml` into your HA config at
   `config/blueprints/automation/m5nanoh2_plant_pump/plant_pump_schedule.yaml`.
2. *Settings → Automations & scenes → Blueprints → ⋮ → Reload blueprints*.

**Then create the automation:**

1. *Blueprints* → **M5NanoH2 Plant Pump — time-of-day + soil watering** → *Create
   automation*.
2. Fill the inputs:
   - **Pump switch** → `switch.<dev>_pump`
   - **Auto-water master switch** → `switch.<dev>_auto`
   - **Soil moisture sensor** → `sensor.<dev>_soil`
   - **Watering time**, **Dry/Wet threshold %**, **Max runtime (s)**
   - *(optional)* **Rain / skip veto** (a rain `binary_sensor` or an `input_boolean`)
   - *(optional)* **Require dry soil at the scheduled time**
3. Save. Ensure `switch.<dev>_auto` is **ON** — the automation does nothing while it is
   off.

### How the blueprint behaves

- **Triggers (OR):** at `watering_time` each day, **or** the moment soil drops below
  `dry_threshold` (30 s debounce).
- **Conditions:** the auto master switch is ON; the rain/skip sensor is OFF/unset; the
  soil is currently below `wet_threshold` (an unknown reading is treated as *wet* → pump
  stays off, fail-safe). If *Require dry at schedule* is ON, a scheduled run also needs
  soil below `dry_threshold`.
- **Action:** turn the pump **on**, then `wait_template` until soil reaches
  `wet_threshold` **or** `max_runtime` seconds elapse (whichever first), then turn the
  pump **off**. This mirrors the firmware `onTime`/attr `0x0000` timed-on as a second,
  HA-side layer.

---

## 3. How firmware interval vs HA time-of-day complement each other

Two independent scheduling layers, deliberately overlapping for resilience:

| | Firmware interval auto-water | HA time-of-day (this blueprint) |
|---|---|---|
| **When** | Every `auto_interval_s` since last run (no clock) | Specific clock times / on-moisture-drop |
| **Runs when HA is down?** | **Yes** — fully autonomous | No — needs HA + Zigbee online |
| **Smart vetoes** (rain, forecast, holidays) | No | Yes |
| **Enable flag** | `switch.<dev>_auto` (EP11) | `switch.<dev>_auto` + this automation |
| **Safety (max-runtime, cooldown, dry-run)** | **Authoritative** — enforced on-device | Advisory second layer |

**They cannot over-water each other.** Both layers respect the same soil hysteresis:
the firmware won't start if soil is already above `wet_threshold`, and the blueprint's
wet-check condition does the same. So even if a firmware interval run and an HA scheduled
run land close together, the second one sees a wet plant and skips. The firmware's
`min_off_time_s` cooldown and hard `max_runtime_s` timer are the ultimate backstops — they
apply no matter what commanded the pump on, which is why the blueprint's *Max runtime*
should be **≤** the firmware's `max_runtime_s`.

**Recommended setups:**

- **HA-primary, firmware-fallback (recommended).** Keep `switch.<dev>_auto` ON. Set the
  firmware `auto_interval_s` to a long value (e.g. 24–48 h) so the on-device loop only
  kicks in if HA has been silent that long. HA drives normal wall-clock watering; the
  firmware keeps the plant alive if HA/Zigbee goes down. Soil hysteresis prevents doubling.
- **HA-only.** Set firmware `auto_interval_s` to `0` (disable the on-device interval) and
  let this blueprint be the sole scheduler. You lose the offline safety net but avoid any
  overlap entirely. The firmware safety timers still apply.
- **Firmware-only.** Don't create the automation; just set the firmware thresholds and
  interval. No wall-clock precision, but fully offline.

Set the shared thresholds (`dry_threshold_pct` / `wet_threshold_pct`) identically in both
the firmware config numbers and the blueprint inputs to keep behaviour consistent.

---

## 4. Provenance / license

`plant_pump_schedule.yaml` is **original work under MIT** (repo `LICENSE`). It was
clean-room authored from three standard HA primitives (time trigger, numeric_state
trigger, `switch.turn_on/off` + `wait_template`). The community blueprints *Multi Zone
Irrigation* (TheFreaker86), *Automated Plant Watering v1* (genebean) and *Smart Garden
Irrigation V1.0* (AbleMonster) were consulted for structure only — **no code was copied**;
none carries an explicit permissive license (see `docs/REUSE.md` §3).
