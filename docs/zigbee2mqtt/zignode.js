// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Ilia Arestov
//
// Zigbee2MQTT external converter for the ZigNode (ESP32-H2, esp-zigbee-lib 1.6.x).
//
// INSTALL (Zigbee2MQTT >= 2.0):
//   1. Copy this file to  <z2m-data>/external_converters/zignode.js
//   2. Restart Zigbee2MQTT, then pair (or Reconfigure) the device.
//
// Matches the firmware in components/zignode/src/zigbee_device.c EXACTLY:
//   - Basic identity: manufacturerName "ilia-ae", modelId "ZigNode.H2" / ".C6" / ".C6Exp".
//   - Endpoints: pump=10, auto=11, soil=13 on every board, plus climate=14 where the ENV Pro
//     (BME688) unit can be fitted. EP14 is a NEW endpoint, so a device that gains it must be
//     RE-PAIRED, not Reconfigured — the coordinator caches the interview and will otherwise
//     keep serving the endpoint list it learned first (docs/ZIGBEE.md).
//   - Standard clusters (genOnOff on EP10/EP11, genDeviceTempCfg on EP10, Relative Humidity on
//     EP13, Temperature/Humidity/Pressure/CO2 on EP14, Identify) are handled by modernExtend —
//     they decode fine.
//   - Relative Humidity 0x0405 is declared TWICE: EP13 carries soil, EP14 carries air. Same
//     cluster on two endpoints is exactly how ZCL expresses two of one quantity, and doing it
//     that way is what lets EP13 keep its meaning so no existing entity moves.
//   - The custom config cluster 0xFC00 (on EP10) is a PLAIN custom cluster: the firmware
//     declares its attributes with esp_zb_custom_cluster_add_custom_attr() and emits plain
//     (non-manufacturer) ZCL frames. So this converter matches it by NUMERIC cluster id
//     (0xFC00) and NUMERIC attribute id — NOT by a registered cluster name.
//
// WHY numeric-id matching instead of m.deviceAddCustomCluster():
//   deviceAddCustomCluster only attaches the cluster *name* to device.customClusters on the
//   Z2M "start"/reconfigure events and never persists it (Z2M #22425). When the device's
//   readResponses/reports arrive with the cluster unattached, zigbee-herdsman falls back to a
//   synthetic unnamed cluster, so data comes keyed by numeric attribute ids and the cluster
//   logs as `undefined` — reads never decode and configure throws "has no input cluster".
//   Matching the raw numeric ids (the SmartHomeScene DIY pattern) sidesteps that entirely and
//   needs no firmware change. See docs/TROUBLESHOOTING.md.

const m = require('zigbee-herdsman-converters/lib/modernExtend');
const exposes = require('zigbee-herdsman-converters/lib/exposes');
const e = exposes.presets;
const ea = exposes.access;

const PUMP_EP = 10;
const CLUSTER = 0xFC00;                 // referenced by NUMBER, never by name

// ZCL data types (must match the firmware attribute declarations)
const T = {U8: 0x20, U16: 0x21, U32: 0x23, S8: 0x28, STR: 0x42};

// Rule/enum/bitmap fields are plain unsigned ints on the wire; the firmware validates
// ranges, so we expose them as numbers and let the HA script give them meaning.

// The plain config attributes on EP10 / cluster 0xFC00. `pump_mode` (0x0009) is an enum and
// is handled separately below. Access: ALL = read+write, STATE_GET = read-only (diagnostic),
// SET = write-only (command-style). `exp: true` marks the attributes that only carry meaning
// with the ENV Pro / Unit ASR plugged in: the firmware declares them on every board so one
// converter serves all three, but they are exposed only on ZigNode.C6Exp — on the others they
// would be Home Assistant entities that can never hold a value.
const ATTRS = [
    {prop: 'max_runtime_s',    id: 0x0000, type: T.U16, access: 'ALL', cat: 'config', unit: 's', min: 1, max: 3600, desc: 'Max pump runtime (safety cap)'},
    {prop: 'min_off_time_s',   id: 0x0001, type: T.U16, access: 'ALL', cat: 'config', unit: 's', min: 0, max: 3600, desc: 'Min off/cooldown between runs'},
    {prop: 'dry_threshold_pct',id: 0x0002, type: T.U8,  access: 'ALL', cat: 'config', unit: '%', min: 0, max: 100,  desc: 'Start auto-water below this soil %'},
    {prop: 'wet_threshold_pct',id: 0x0003, type: T.U8,  access: 'ALL', cat: 'config', unit: '%', min: 0, max: 100,  desc: 'Stop auto-water above this soil %'},
    {prop: 'auto_interval_s',  id: 0x0004, type: T.U32, access: 'ALL', cat: 'config', unit: 's', min: 0, max: 604800, desc: 'Interval between auto-water cycles'},
    {prop: 'auto_duration_s',  id: 0x0005, type: T.U16, access: 'ALL', cat: 'config', unit: 's', min: 0, max: 3600, desc: 'Auto-water pulse duration'},
    {prop: 'moist_raw_air',    id: 0x0006, type: T.U16, access: 'ALL', cat: 'config', min: 0, max: 4095, desc: 'Dry (air) ADC calibration point'},
    {prop: 'moist_raw_water',  id: 0x0007, type: T.U16, access: 'ALL', cat: 'config', min: 0, max: 4095, desc: 'Wet (water) ADC calibration point'},
    {prop: 'status_flags',     id: 0x0008, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: 'Pump status flags bitmask (maxrun/cooldown/dryrun/...)'},
    {prop: 'pump_pulse_s',     id: 0x0018, type: T.U16, access: 'SET', unit: 's', min: 0, max: 600,
     desc: 'Water for exactly this many seconds, then stop WITHOUT a further command. 0 uses the '
         + "device's configured dose. Sending again while it runs ADDS that many seconds; the total "
         + 'stays bounded by max_runtime_s counted from the first ON, so repeats can never run away'},
    {prop: 'ir_nec',           id: 0x000A, type: T.U32, access: 'SET', cat: 'config', min: 0, max: 4294967295, desc: 'Transmit an IR NEC frame: write (address << 16) | command'},
    {prop: 'evtlog_count',     id: 0x000B, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', desc: 'Number of events stored in the persistent event ring'},
    {prop: 'evtlog_select',    id: 0x000C, type: T.U16, access: 'ALL', cat: 'config', min: 0, max: 1024, desc: 'Event-log cursor: write index i (0 = oldest) to select an event'},
    {prop: 'evtlog_entry',     id: 0x000D, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', desc: 'Packed selected event = (type << 24) | (boot << 16) | arg'},
    {prop: 'evtlog_time',      id: 0x000E, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', desc: 'Uptime (s) of the selected event'},

    /* ---- watering engine: moisture ingest + diagnostics (0x0010..) ---- */
    {prop: 'ext_moisture_pct',  id: 0x0010, type: T.U8,  access: 'SET',       cat: 'config',     min: 0, max: 255, desc: 'Home Assistant writes the soil moisture here (0-100). Write 255 when the sensor is UNAVAILABLE — writing 0 would read as bone dry and water the plant'},
    {prop: 'moisture_age_min',  id: 0x0011, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: 'Age of the moisture value the engine would use (255 = none)'},
    {prop: 'moisture_effective',id: 0x0012, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: 'Moisture the engine would use right now (255 = none/stale -> it will NOT water)'},
    {prop: 'moisture_source',   id: 0x0013, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: '0 = on-board ADC, 1 = written by HA, 2 = bound Zigbee sensor'},
    {prop: 'engine_state',      id: 0x0014, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: '0 idle, 1 pulsing, 2 soaking, 3 standing down for a manual run'},
    {prop: 'engine_veto',       id: 0x0015, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: 'Why nothing happened: 1 automation off, 2 boot grace, 3 pump busy, 4 no rule, 5 not due, 6 no clock, 7 moisture stale, 8 not dry, 9 min gap, 10 daily budget, 11 rule budget, 12 max runs, 13 blocked'},
    {prop: 'today_run_s',       id: 0x0016, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', unit: 's', desc: "Automation pump-seconds used in today's budget"},
    {prop: 'today_runs',        id: 0x0017, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: 'Automation cycles started today'},

    /* ---- watering program: global limits (0x0020..) ---- */
    {prop: 'daily_budget_s',    id: 0x0020, type: T.U16, access: 'ALL', cat: 'config', unit: 's', min: 0, max: 3600, desc: 'Hard cap on automated pump-seconds per day — the backstop behind every rule'},
    {prop: 'daily_max_runs',    id: 0x0021, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 50,   desc: 'Hard cap on automated cycles per day'},
    {prop: 'global_min_gap_min',id: 0x0022, type: T.U16, access: 'ALL', cat: 'config', unit: 'min', min: 0, max: 1440, desc: 'Minimum gap between ANY two automated cycles'},
    {prop: 'moist_max_age_min', id: 0x0023, type: T.U16, access: 'ALL', cat: 'config', unit: 'min', min: 1, max: 1440, desc: 'A moisture reading older than this is stale; rules that need moisture then refuse to water'},
    {prop: 'active_profile',    id: 0x0024, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 3, desc: 'Which profile is active; a rule only runs if its profile mask includes it'},
    {prop: 'program_flags',     id: 0x0025, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 3, desc: 'bit0 = allow watering WITHOUT a moisture reading (fail-open, dangerous), bit1 = resume an interrupted soak cycle after a reboot'},
    {prop: 'boot_grace_s',      id: 0x0026, type: T.U16, access: 'ALL', cat: 'config', unit: 's', min: 0, max: 3600, desc: 'No automation for this long after a boot'},
    {prop: 'program_serial',    id: 0x0027, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', desc: 'Increments on every accepted program edit'},

    /* ---- rule editor: cursor + staging + explicit commit (0x0030..) ----
       Write rule_select = i, then the rule_* fields (they edit a STAGING copy only, so the
       engine never sees a half-written rule), then rule_commit = 1 to apply. */
    {prop: 'rule_select',       id: 0x0030, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 7, desc: 'Which rule (0-7) the rule_* fields below refer to. Writing this loads that rule into the editor'},
    {prop: 'rule_enabled',      id: 0x0031, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 1, desc: 'Rule on/off (staged until rule_commit)'},
    {prop: 'rule_trigger',      id: 0x0032, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 4, desc: '0 disabled, 1 time-of-day, 2 every N minutes, 3 moisture below, 4 on demand'},
    {prop: 'rule_action',       id: 0x0033, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 2, desc: '0 nothing, 1 single pulse, 2 soak loop (pulse, wait, re-check)'},
    {prop: 'rule_profiles',     id: 0x0034, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 15, desc: 'Profile bitmask: bit0 = profile 0 ... bit3 = profile 3'},
    {prop: 'rule_tod_min',      id: 0x0035, type: T.U16, access: 'ALL', cat: 'config', unit: 'min', min: 0, max: 1439, desc: 'Time of day in minutes past midnight (needs a clock on the device)'},
    {prop: 'rule_dow_mask',     id: 0x0036, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 127, desc: 'Weekday bitmask: bit0 = Monday ... bit6 = Sunday'},
    {prop: 'rule_every_min',    id: 0x0037, type: T.U16, access: 'ALL', cat: 'config', unit: 'min', min: 0, max: 10080, desc: 'For the every-N-minutes trigger: how often to re-evaluate'},
    {prop: 'rule_min_gap_min',  id: 0x0038, type: T.U16, access: 'ALL', cat: 'config', unit: 'min', min: 0, max: 10080, desc: 'Minimum gap between two runs OF THIS RULE'},
    {prop: 'rule_budget_s',     id: 0x0039, type: T.U16, access: 'ALL', cat: 'config', unit: 's', min: 0, max: 3600, desc: "This rule's own daily pump-second budget (0 = only the global one)"},
    {prop: 'rule_cond_flags',   id: 0x003A, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 63, desc: 'Conditions: bit0 moisture below, bit1 time window, bit2 min gap, bit3 rule budget, bit4 require clock, bit5 require a fresh reading'},
    {prop: 'rule_moist_below',  id: 0x003B, type: T.U8,  access: 'ALL', cat: 'config', unit: '%', min: 0, max: 100, desc: 'Water only when soil moisture is below this'},
    {prop: 'rule_moist_stop',   id: 0x003C, type: T.U8,  access: 'ALL', cat: 'config', unit: '%', min: 0, max: 100, desc: 'Stop a soak loop once soil moisture is above this (100 = no target, stop on pulse count)'},
    {prop: 'rule_pulse_s',      id: 0x003D, type: T.U16, access: 'ALL', cat: 'config', unit: 's', min: 0, max: 3600, desc: 'How long one pump pulse runs (still clamped by max_runtime_s)'},
    {prop: 'rule_soak_s',       id: 0x003E, type: T.U16, access: 'ALL', cat: 'config', unit: 's', min: 0, max: 3600, desc: 'Wait between soak pulses so the water can spread'},
    {prop: 'rule_max_pulses',   id: 0x003F, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 20, desc: 'Maximum pulses in one soak cycle'},
    // Two more rule fields whose ids sit outside the 0x0030 block because that block was full.
    // Staged and committed exactly like the ones above, and listed here so rule_write picks them
    // up from the `rule_` prefix like everything else.
    {prop: 'rule_tod_catchup',  id: 0x007E, type: T.U8,  access: 'ALL', cat: 'config', unit: 'min', min: 0, max: 255, desc: 'Time-of-day trigger: still fire up to this many minutes late. 0 means a device that was rebooting, or had no clock yet, at the appointed minute skips that day entirely and says nothing'},
    {prop: 'rule_time_window',  id: 0x007F, type: T.U32, access: 'ALL', cat: 'config', min: 0, max: 4294967295, desc: 'Allowed window packed as (start_min << 16) | end_min, both minutes past midnight — one id for both halves, the same trick ir_nec uses, so a window can never land half-written. Only enforced when cond_flags bit1 is set, and the firmware reads start == end as "no window" — so bit1 over a zero window does NOT veto anything, it just adds the require-clock check and the rule still runs at any hour. rule_write takes plain "win_start_min"/"win_end_min" instead of the shift'},
    {prop: 'rule_commit',       id: 0x0040, type: T.U8,  access: 'SET', cat: 'config', min: 0, max: 3, desc: '1 = validate and save the edited rule, 2 = discard the edits, 3 = clear the slot'},
    {prop: 'rule_valid',        id: 0x0041, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: 'Validator verdict for the rule being edited: 0 = ok, non-zero = would be rejected'},
    {prop: 'run_rule_now',      id: 0x0042, type: T.U8,  access: 'SET', cat: 'config', min: 0, max: 255, desc: 'Run rule i once now (every safety gate still applies); 255 = abort the running cycle'},

    // Wi-Fi maintenance window — ESP32-C6 only. The attributes exist on both boards so one
    // converter serves both; on the H2 the state simply reads 5 (not built in).
    // max is 65535 and not 1440 because the firmware reads 65535 as ZN_WIFI_HOLD_OPEN and takes
    // the hold branch of zn_wifi_open(). Clamping this entity to a day was the only thing hiding
    // a capability the device has always had.
    {prop: 'wifi_window',       id: 0x0050, type: T.U16, access: 'SET', cat: 'config', unit: 'min', min: 0, max: 65535, desc: 'Bring Wi-Fi up for N minutes so the device is reachable over HTTP, then shut it down again. 0 closes it now; 65535 HOLDS it open with no timer, which also means nothing will ever close it for you. Refused while the pump is running, and Zigbee is less reliable while it is open'},
    {prop: 'wifi_state',        id: 0x0051, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: '0 off, 1 connecting, 2 connected, 3 refused (pump was running), 4 failed, 5 not built in'},
    {prop: 'wifi_ip4',          id: 0x0052, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', desc: 'IPv4 address as a 32-bit number while the window is open; 0 otherwise'},
    {prop: 'wifi_window_left',  id: 0x0053, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', unit: 'min', desc: 'Minutes before the window closes itself'},
    {prop: 'web_panel',         id: 0x0055, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 1, desc: 'Start (1) or stop (0) the web panel RIGHT NOW. Transient — what happens after a reconnect is web_autostart'},
    {prop: 'web_autostart',     id: 0x0056, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 1, desc: 'Whether the web panel comes up on its own when Wi-Fi connects. Persisted, on by default'},
    {prop: 'ping_ms',           id: 0x0057, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', unit: 'ms', desc: 'Round trip from the DEVICE to its ping target (the gateway by default); 0 = no reply. Measured on the device because a ping from elsewhere only proves the path from where you are standing'},
    {prop: 'ping_loss_pct',     id: 0x0058, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', unit: '%', desc: 'Packet loss since the Wi-Fi link came up — the number that shows what sharing one radio with Zigbee costs'},
    {prop: 'total_run_s',       id: 0x0059, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', unit: 's', desc: 'Lifetime pump-seconds, persisted across reboots'},
    {prop: 'energy_wh',         id: 0x005A, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', unit: 'Wh', desc: 'Runtime x the pump\'s rated power (CONFIG_ZIGNODE_POWER_MW). An ESTIMATE — there is no current sensor on the board, so 0 means the rating was left unset'},
    {prop: 'time_source',       id: 0x005B, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: 'Where the wall clock came from: 0 none (time-of-day rules refuse to run), 1 the Zigbee coordinator, 2 SNTP'},
    {prop: 'time_age_s',        id: 0x005C, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', unit: 's', desc: 'Seconds since the clock was last synced'},
    {prop: 'zed_poll_s',        id: 0x0054, type: T.U16, access: 'ALL', cat: 'config', unit: 's', min: 1, max: 3600, desc: 'End Device role only: how often the device polls its parent. Does NOT delay commands (the receiver stays on) — it is how buffered messages are collected. Not persisted: a reboot returns to the built-in value. Ignored on a Router build'},

    /* ---- what the Wi-Fi window numbers above cannot say (0x007C..) ---- */
    {prop: 'wifi_hold_state',   id: 0x007C, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', desc: 'What is keeping Wi-Fi up: 0 windowed or closed, 1 held open with no timer, 2 always-on by build config. wifi_state 2 with wifi_window_left 0 is all three of those at once, and there is nothing else that separates "somebody held it open" from "it is about to close on its own"'},
    {prop: 'wifi_rssi',         id: 0x007D, type: T.S8,  access: 'STATE_GET', cat: 'diagnostic', unit: 'dBm', desc: 'Signal of the Wi-Fi association, 0 when not associated. The one Wi-Fi number worth having BEFORE the window opens: it answers "will the OTA upload survive" without spending a window to find out. Below -75 dBm expect an upload to stall'},

    /* ---- device-wide settings with no other remote path (0x0077..) ---- */
    {prop: 'timezone',          id: 0x0077, type: T.STR, access: 'ALL', cat: 'config', desc: 'POSIX TZ string, e.g. "GST-4" or "CET-1CEST,M3.5.0,M10.5.0/3"; 39 characters max. It has to be the rule and not a UTC offset, because an offset cannot express DST and a 06:00 watering rule would then slip an hour twice a year. On the H2 there is no Wi-Fi and so no web panel — this is the ONLY way to move the device off the zone it was built with, while the coordinator it takes its clock from may be in another country'},
    {prop: 'antenna_external',  id: 0x0078, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 1, desc: '0 = on-board ceramic antenna, 1 = external u.FL. Wi-Fi and 802.15.4 share the one antenna, so this can cut the very link that carried the write — the read-back is what makes trying it survivable. A board with no RF switch rejects the write instead of pretending'},
    {prop: 'display_flip',      id: 0x0079, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 1, desc: 'Rotate the OLED 180° for a device mounted upside down. Persisted, so this is genuinely set-it-once-from-anywhere. A board with no display rejects the write'},
    {prop: 'display_autopage',  id: 0x007A, type: T.U8,  access: 'ALL', cat: 'config', min: 0, max: 1, desc: 'Cycle the OLED through its pages on a timer (1), or hold whichever page the button selected (0). A board with no display rejects the write'},

    /* ---- ENV Pro (BME688): why to believe the EP14 clusters, or not (0x0060..) ----
       The measurements themselves are on standard clusters on EP14. These are the numbers that
       say whether those measurements have been earned — a measurement cluster can only report
       "invalid", it can never report WHY. */
    {prop: 'env_state',         id: 0x0060, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', exp: true, desc: '0 = no sensor plugged in, 1 = present but still warming up, 2 = live. "Nothing is plugged in" and "the heater has not settled yet" are the whole diagnosis and they look identical from the temperature entity, which shows unknown for both'},
    {prop: 'gas_ohm',           id: 0x0061, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', exp: true, unit: 'Ω', desc: 'Raw MOX film resistance — the one MEASUREMENT every index below is estimated from, and the number that explains a drifting index. 0 means the heater has not reached its setpoint, so there is no reading; zero ohms is not something the film can produce, which is what makes that sentinel unambiguous'},
    {prop: 'iaq_baseline_ohm',  id: 0x0062, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', exp: true, unit: 'Ω', desc: 'The clean-air baseline gas_ohm is scored against. Comparing the two is the only remote way to tell "the room got worse" from "the baseline drifted"'},
    {prop: 'iaq',               id: 0x0063, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', exp: true, min: 0, max: 500, desc: 'Air quality index 0-500, BSEC convention: HIGHER = WORSE. Computed from gas resistance and humidity, not measured — check iaq_accuracy before acting on it'},
    {prop: 'iaq_accuracy',      id: 0x0064, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', exp: true, min: 0, max: 3, desc: 'How much the indices have earned: 0 unreliable (nothing measured, heater unstable, or the sample went stale), 1 burn-in and still drifting, 2 baseline established but moving, 3 stable and worth acting on. Below 2 the numbers track relative change only — do not build an alert on an absolute value'},
    {prop: 'bvoc_ppb',          id: 0x0065, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', exp: true, unit: 'ppb', desc: 'Breath-VOC EQUIVALENT inferred from the gas resistance. No MOX film measures individual compounds, so this is a load figure with a familiar unit, not a concentration — same caveat as the CO2 entity, and iaq_accuracy applies to both'},
    {prop: 'iaq_warmup_s',      id: 0x0066, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', exp: true, unit: 's', desc: 'Burn-in still to run before the indices are trusted (0 = done). Turns "these numbers are untrusted" into "untrusted for another N seconds", which is the difference between waiting and debugging'},
    {prop: 'iaq_age_s',         id: 0x0067, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', exp: true, unit: 's', desc: 'Seconds since the sample the indices were computed from. Separate from env_age_s on purpose: a dead heater freezes this one while temperature and humidity keep refreshing, and a single age would hide exactly that failure'},
    {prop: 'env_age_s',         id: 0x0068, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', exp: true, unit: 's', desc: 'Seconds since the last temperature/humidity/pressure sample. This one climbing means the sensor itself has stopped answering'},

    /* ---- Unit ASR voice recognition (0x0070..) ---- */
    {prop: 'voice_state',       id: 0x0070, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', exp: true, desc: '0 = not built in or the serial port never opened, 1 = listening (a well-formed frame has arrived), 2 = port open but nothing has ever framed. The unit has no address and no ID register, so a frame arriving is the only proof it is plugged in — which is why 2 is a state and not simply "absent"'},
    {prop: 'voice_command_id',  id: 0x0071, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', exp: true, desc: 'Raw id of the last recognised phrase, 0 = nothing heard since boot. The device owns the id; the spoken words for it are in the voice_command entity'},
    {prop: 'voice_count',       id: 0x0072, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', exp: true, desc: 'Recognitions since boot'},
    {prop: 'voice_age_s',       id: 0x0073, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', exp: true, unit: 's', desc: 'Seconds since that phrase was heard'},
    {prop: 'voice_stray',       id: 0x0074, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', exp: true, desc: 'Bytes thrown away while resynchronising. Climbing while voice_count stays put is the baud/framing signature — without it, a miswired unit and an unplugged one are both just silence'},
    {prop: 'voice_wake_left_s', id: 0x0075, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', exp: true, unit: 's', desc: 'Seconds left in which a spoken pump command will be accepted. 0 means the window is shut — and also 0 when no window is configured at all, so read voice_wake_gated before concluding anything'},
    {prop: 'voice_wake_gated',  id: 0x0076, type: T.U8,  access: 'STATE_GET', cat: 'diagnostic', exp: true, desc: '1 = a wake window exists, so voice_wake_left_s = 0 really does mean "shut". 0 = no window is configured, so commands are always accepted and the 0 above means nothing'},
];

const PUMP_MODE_ID = 0x0009;
const PUMP_MODE_LOOKUP = {relay: 0, transistor: 1, both: 2};
const PUMP_MODE_REVERSE = {0: 'relay', 1: 'transistor', 2: 'both'};

// Reboot acts only on 0xA5, and the magic value is the point: a coordinator that replays cached
// attribute writes after a rejoin must not be able to restart the node, and a rejoin is the one
// moment a restart is least welcome. Kept out of ATTRS because it is an action, not a number.
const REBOOT_ID = 0x007B;
const REBOOT_MAGIC = 0xA5;

// The M5Stack Unit ASR built-in vocabulary, verbatim from asr.c's CMDS table (which is itself
// verbatim from UNIT-ASR-Command_EN.pdf). The device owns the ID and this converter owns the
// label — shipping the words as a ZCL character string would put a presentation decision on the
// wire and cost a reflash to change one of them.
const ASR_LAST_ID = 0x0071;
const ASR_WORDS = {
    0x01: 'up',                 0x02: 'down',               0x03: 'left',
    0x04: 'turn left',          0x05: 'right',              0x06: 'turn right',
    0x07: 'forward',            0x08: 'front',              0x09: 'backward',
    0x0A: 'back',
    0x10: 'open',               0x11: 'close',              0x12: 'start',
    0x13: 'stop',               0x14: 'turn on',            0x15: 'turn off',
    0x16: 'play',               0x17: 'pause',
    0x18: 'turn on the lights', 0x19: 'turn off the lights',
    0x1A: 'previous',           0x1B: 'next',
    0x20: 'zero',               0x21: 'one',                0x22: 'two',
    0x23: 'three',              0x24: 'four',               0x25: 'five',
    0x26: 'six',                0x27: 'seven',              0x28: 'eight',
    0x29: 'nine',
    0x30: 'ok',                 0x31: 'hi, A S R',          0x32: 'hello',
    0x40: 'increase volume',    0x41: 'decrease volume',
    0x42: 'maximum volume',     0x43: 'medium volume',      0x44: 'minimum volume',
    0x45: 'check firmware version',
    0xFE: 'factory command',    0xFF: 'hi, M five',
};
// 0 is M5's "unknown command word" sentinel and is never transmitted, which is what makes it
// usable as "nothing heard yet". Anything else off the table gets one bucket rather than a raw
// number: an enum whose state leaves its own option list is an entity Home Assistant complains
// about, and the raw id is already an entity of its own.
const asrWord = (id) => (ASR_WORDS[id] !== undefined ? ASR_WORDS[id] : (id === 0 ? 'none' : 'unknown id'));
const ASR_WORD_VALUES = ['none', ...Object.values(ASR_WORDS), 'unknown id'];

const byProp = Object.fromEntries(ATTRS.map((a) => [a.prop, a]));
// Attribute-id keys arrive as strings on the herdsman `data` object; index by String(id).
const byId = Object.fromEntries(ATTRS.map((a) => [String(a.id), a]));

// ---- fromZigbee: decode the plain 0xFC00 cluster by numeric ids ----
// The firmware sends plain (non-manufacturer) frames for 0xFC00, and this converter does NOT
// register the cluster name (deviceAddCustomCluster is unreliable — Z2M #22425). So herdsman
// leaves the cluster unresolved and emits msg.cluster as the ID rendered as a STRING ("64512").
// We register the same convert() under BOTH the numeric and the string cluster key so the
// fromZigbee filter (c.cluster === msg.cluster, a strict compare) matches regardless of form.
const convertPumpConfig = (model, msg) => {
    if (!msg.endpoint || msg.endpoint.ID !== PUMP_EP) return;
    const data = msg.data || {};
    const result = {};
    for (const [k, v] of Object.entries(data)) {
        const id = Number(k);
        if (!Number.isFinite(id)) continue;
        if (id === PUMP_MODE_ID) {
            result.pump_mode = PUMP_MODE_REVERSE[v] !== undefined ? PUMP_MODE_REVERSE[v] : v;
            continue;
        }
        const a = byId[String(id)];
        if (a) result[a.prop] = v;
        // The word rides along with every report of the id, so a spoken phrase reaches Home
        // Assistant as one message and can be used as an automation trigger directly.
        if (id === ASR_LAST_ID) result.voice_command = asrWord(v);
    }
    return result;
};
const fzPumpConfig = {cluster: CLUSTER, type: ['readResponse', 'attributeReport'], convert: convertPumpConfig};
const fzPumpConfigStr = {cluster: String(CLUSTER), type: ['readResponse', 'attributeReport'], convert: convertPumpConfig};

// ---- toZigbee: write/read the plain 0xFC00 cluster by numeric ids ----
const writableKeys = ATTRS.filter((a) => a.access === 'ALL' || a.access === 'SET').map((a) => a.prop);
const readableKeys = ATTRS.filter((a) => a.access === 'ALL' || a.access === 'STATE_GET').map((a) => a.prop);

const epOf = (meta) => meta.device.getEndpoint(PUMP_EP);
const idOf = (prop) => byProp[prop].id;
// Reading 20+ ids in one ZCL frame overflows a slow link, so read in groups of 8 and tolerate
// a dropped chunk — the entity just keeps its previous value until the next read.
const readChunked = async (ep, ids) => {
    for (let i = 0; i < ids.length; i += 8) {
        try { await ep.read(CLUSTER, ids.slice(i, i + 8)); } catch (err) { /* slow link */ }
    }
};
// Every rule_* field the device will refresh when the cursor moves (write-only ones excluded).
const ruleFieldIds = ATTRS.filter((a) => a.prop.startsWith('rule_') && a.access !== 'SET')
                          .map((a) => a.id);

const convertSetOne = async (entity, key, value, meta) => {
    const ep = epOf(meta);
    // The rule cursor: after selecting a rule, the device refreshes every rule_* field,
    // so read them back or HA would keep showing the previously edited rule.
    if (key === 'rule_select') {
        await ep.write(CLUSTER, {[idOf('rule_select')]: {value: Number(value), type: T.U8}});
        await readChunked(ep, ruleFieldIds);
        return {state: {rule_select: Number(value)}};
    }
    if (key === 'pump_mode') {
        const v = PUMP_MODE_LOOKUP[value];
        if (v === undefined) throw new Error(`pump_mode must be one of ${Object.keys(PUMP_MODE_LOOKUP)}`);
        await ep.write(CLUSTER, {[PUMP_MODE_ID]: {value: v, type: T.U8}});
        return {state: {pump_mode: value}};
    }
    const a = byProp[key];
    if (!a || (a.access !== 'ALL' && a.access !== 'SET')) return; // read-only -> nothing to write
    if (a.type === T.STR) {
        // The device holds this in a fixed 40-byte buffer; a longer string would be truncated
        // into a DIFFERENT valid TZ rule rather than rejected, which is the worst kind of silence.
        const s = String(value).trim();
        if (s.length > 39) throw new Error(`${key}: at most 39 characters (the device's buffer)`);
        await ep.write(CLUSTER, {[a.id]: {value: s, type: T.STR}});
        return {state: {[key]: s}};
    }
    const num = Number(value);
    await ep.write(CLUSTER, {[a.id]: {value: num, type: a.type}});
    // ir_nec and the command-style attributes are transient: don't echo a stale value into state
    return a.access === 'SET' ? {state: {}} : {state: {[key]: num}};
};

const convertGetOne = async (entity, key, meta) => {
    const ep = epOf(meta);
    if (key === 'pump_mode') { await ep.read(CLUSTER, [PUMP_MODE_ID]); return; }
    const a = byProp[key];
    if (a && a.access !== 'SET') await ep.read(CLUSTER, [a.id]);
};

// ONE converter object per property, deliberately. Zigbee2MQTT remembers which converters it
// already invoked for a single /set message and skips repeats (so that light_onoff_brightness
// cannot fire once per key). A single converter carrying `key: [...every prop]` therefore writes
// only the FIRST key of {"rule_trigger":2,"rule_pulse_s":20,...} and drops the rest silently —
// measured on Z2M 2.12: eight keys in, one ZCL write out. One object per key removes the clash.
const tzPumpConfig = [...new Set([...writableKeys, ...readableKeys, 'pump_mode'])].map((k) => {
    const a = byProp[k];                 // undefined for pump_mode, which is both R and W
    const c = {key: [k]};
    if (!a || a.access === 'ALL' || a.access === 'SET') c.convertSet = convertSetOne;
    if (!a || a.access === 'ALL' || a.access === 'STATE_GET') c.convertGet = convertGetOne;
    return c;
});

// voice_command is derived from 0x0071 by the decoder rather than being an attribute of its own,
// so it needs its own read: a STATE_GET expose whose key has no converter turns every /get into
// a Zigbee2MQTT error line instead of a read.
const tzVoiceCommand = {
    key: ['voice_command'],
    convertGet: async (entity, key, meta) => { await epOf(meta).read(CLUSTER, [ASR_LAST_ID]); },
};

// Reboot is exposed as an action, not as the number it is on the wire: a 0xA5 left sitting in an
// entity reads like a restart that is still pending. The pump-running refusal lives in the
// firmware, so a hand-written MQTT attribute write cannot get around it either.
const tzReboot = {
    key: ['reboot'],
    convertSet: async (entity, key, value, meta) => {
        await epOf(meta).write(CLUSTER, {[REBOOT_ID]: {value: REBOOT_MAGIC, type: T.U8}});
        return {};
    },
};

// ---- rule_write: stage, validate and commit a whole rule in ONE action ----
// Twenty separate /set messages are slow over Zigbee and leave the slot half-edited if one drops.
// This key runs the whole cursor dance in a fixed order: select the slot, stage each field the
// caller supplied, read the validator's verdict and REFUSE to commit a rule the device rejects,
// then commit and re-read so HA shows what actually landed. Accepts an object (MQTT) or a JSON
// string (the HA text field), with or without the `rule_` prefix on field names.
const tzRuleWrite = {
    key: ['rule_write'],
    convertSet: async (entity, key, value, meta) => {
        let v = value;
        if (typeof v === 'string') {
            try { v = JSON.parse(v); } catch (err) { throw new Error(`rule_write: not valid JSON (${err.message})`); }
        }
        if (typeof v !== 'object' || v === null || Array.isArray(v)) {
            throw new Error('rule_write expects an object, e.g. {"index":0,"trigger":2,"every_min":180,"action":1,"pulse_s":20,"enabled":1}');
        }
        const idx = Number(v.index !== undefined ? v.index : v.rule_select);
        if (!Number.isInteger(idx) || idx < 0 || idx > 7) throw new Error('rule_write: "index" must be 0..7');

        // The time window is one packed attribute; fold the two halves people actually think in
        // together here so nobody writing a rule has to shift bits by hand. Either half alone
        // means the other is 0, which is the honest reading of "from midnight" / "until midnight".
        if (v.win_start_min !== undefined || v.win_end_min !== undefined) {
            const ws = Number(v.win_start_min !== undefined ? v.win_start_min : 0);
            const we = Number(v.win_end_min !== undefined ? v.win_end_min : 0);
            const bad = (n) => !Number.isInteger(n) || n < 0 || n > 1439;
            if (bad(ws) || bad(we)) throw new Error('rule_write: "win_start_min"/"win_end_min" must be 0..1439 (minutes past midnight)');
            v = {...v, rule_time_window: ws * 65536 + we};
        }

        const ep = epOf(meta);
        await ep.write(CLUSTER, {[idOf('rule_select')]: {value: idx, type: T.U8}});

        // Walk ATTRS (not the caller's key order) so the device always sees the same sequence.
        const staged = {};
        for (const a of ATTRS) {
            if (!a.prop.startsWith('rule_') || a.access !== 'ALL' || a.prop === 'rule_select') continue;
            const given = v[a.prop] !== undefined ? v[a.prop] : v[a.prop.slice(5)];
            if (given === undefined) continue;
            const num = Number(given);
            if (!Number.isFinite(num)) throw new Error(`rule_write: ${a.prop} must be a number`);
            await ep.write(CLUSTER, {[a.id]: {value: num, type: a.type}});
            staged[a.prop] = num;
        }

        if (v.commit === false) {                       // stage only, for a dry run
            await readChunked(ep, [idOf('rule_valid')]);
            return {state: {...staged, rule_select: idx}};
        }

        // Ask the device what it thinks of the staged rule before making it live. If the read
        // itself fails we still commit: the firmware validates again and rejects on its own.
        let verdict;
        try {
            const r = await ep.read(CLUSTER, [idOf('rule_valid')]);
            verdict = r && r[String(idOf('rule_valid'))];
        } catch (err) { /* slow link -> let the firmware be the authority */ }
        if (verdict) throw new Error(`rule_write: device rejected rule ${idx} (rule_valid=${verdict}); nothing was committed`);

        await ep.write(CLUSTER, {[idOf('rule_commit')]: {value: 1, type: T.U8}});
        await readChunked(ep, [...ruleFieldIds, idOf('program_serial')]);
        return {state: {...staged, rule_select: idx}};
    },
};

// ---- exposes for the 0xFC00 entities ----
// `sensors` is true only for the board that can carry the ENV Pro and Unit ASR; see the `exp`
// note on ATTRS for why the split is here and not in the firmware.
const configExposesFor = (sensors) => {
    const list = ATTRS.filter((a) => sensors || !a.exp).map((a) => {
        let x = a.type === T.STR ? e.text(a.prop, ea[a.access])
                                 : e.numeric(a.prop, ea[a.access]);
        x = x.withDescription(a.desc);
        if (a.unit !== undefined) x = x.withUnit(a.unit);
        if (a.min !== undefined) x = x.withValueMin(a.min);
        if (a.max !== undefined) x = x.withValueMax(a.max);
        if (a.cat) x = x.withCategory(a.cat);
        return x;
    });
    list.push(
        e.enum('pump_mode', ea.ALL, Object.keys(PUMP_MODE_LOOKUP))
            .withDescription('Pump driver: relay (G2), transistor (G1), or both (default; moisture off)')
            .withCategory('config'),
        e.enum('water', ea.SET, ['pulse'])
            .withDescription('One tap = one dose, which then stops by itself. Deliberately not an '
                + 'on/off switch: an ON that depends on a later OFF arriving puts the water on the '
                + "network's reliability, and a coordinator restart or a lost route would leave the "
                + 'pump running. Tap again while it runs to add another dose.'),
        e.enum('reboot', ea.SET, ['reboot'])
            .withDescription('Restart the device now. Refused by the firmware while the pump is '
                + 'running, so this cannot leave a valve open. On the H2 there is no Wi-Fi and no '
                + 'web panel, which makes this the only way to recover a wedged node without '
                + 'walking to it.')
            .withCategory('config'),
        e.text('rule_write', ea.SET)
            .withDescription('Write a whole rule in one action, as JSON: ' +
                '{"index":0,"trigger":2,"every_min":180,"action":1,"pulse_s":20,"moist_below":30,' +
                '"cond_flags":33,"win_start_min":360,"win_end_min":540,"tod_catchup":30,' +
                '"enabled":1}. Only the fields you list are changed; the device validates before ' +
                'anything goes live. Add "commit":false to stage without saving.')
            .withCategory('config'),
    );
    if (sensors) {
        list.push(
            e.enum('voice_command', ea.STATE_GET, ASR_WORD_VALUES)
                .withDescription('The last phrase the voice unit recognised, looked up from '
                    + 'voice_command_id. Reported the moment it is heard, so a spoken word can be '
                    + 'an automation trigger; it stays put afterwards, so pair it with voice_age_s '
                    + 'if you need to know that it was just now.')
                .withCategory('diagnostic'),
        );
    }
    return list;
};

// ---- the plain-custom-cluster part as a self-contained modernExtend ----
// One tap = one dose. Writes 0 rather than a number of seconds so the DEVICE owns the dose length:
// the firmware clamps to its own cap regardless, and a converter that hardcoded a duration would
// disagree with the device the moment ZIGNODE_ZB_PULSE_S changed.
const tzWater = {
    key: ['water'],
    convertSet: async (entity, key, value, meta) => {
        await entity.write(0xFC00, {0x0018: {value: 0, type: 0x21}}, {disableDefaultResponse: true});
        // No state echo: the pulse is an action, not a setting, and reporting 'pulse' back would
        // leave a stale value sitting in the entity forever.
        return {};
    },
};

const zignodeConfigFor = (sensors) => ({
    isModernExtend: true,
    fromZigbee: [fzPumpConfig, fzPumpConfigStr],
    toZigbee: [...tzPumpConfig, tzRuleWrite, tzWater, tzReboot, tzVoiceCommand],
    exposes: configExposesFor(sensors),
    configure: [
        async (device) => {
            // Read initial values by NUMERIC cluster id — no name lookup, so this can never
            // throw "has no input cluster". Tolerant: a slow link shouldn't fail the interview.
            try {
                const ep = device.getEndpoint(PUMP_EP);
                // Read in chunks of 8: one read of ~60 attribute ids would exceed a single
                // APS payload (2 bytes per id in the request, up to 8 per attribute in the
                // response), and the whole read would fail rather than truncate.
                const ids = ATTRS.filter((a) => a.access !== 'SET' && (sensors || !a.exp))
                                 .map((a) => a.id).concat([PUMP_MODE_ID]);
                for (let i = 0; i < ids.length; i += 8) {
                    try { await ep.read(CLUSTER, ids.slice(i, i + 8)); } catch (e) { /* slow link */ }
                }
            } catch (e) { /* best-effort; entities still work on demand */ }
        },
        // Report cadence. This device is a mains ROUTER (never sleeps), so a fast heartbeat is
        // free. Z2M's own configureReporting overrides any firmware interval, so we set it here
        // (also tunable without reflashing). max 15 s heartbeat + report on change. onOff on
        // EP10 (pump) + EP11 (auto); soil humidity on EP13.
        //
        // EP14 is the exception and gets a slow cadence: a pump either is or is not running and
        // you want to know within a second, but a room's temperature reported every 15 s is a
        // thousand pointless frames an hour on a radio the Wi-Fi window already competes with.
        // The bind these depend on is done by the m.temperature/m.humidity/... extends, which
        // run before this one.
        async (device) => {
            const rep = (attribute, reportableChange) => ([{
                attribute, minimumReportInterval: 1, maximumReportInterval: 15, reportableChange,
            }]);
            const slow = (attribute, reportableChange) => ([{
                attribute, minimumReportInterval: 10, maximumReportInterval: 300, reportableChange,
            }]);
            try { await device.getEndpoint(10).configureReporting('genOnOff', rep('onOff', 0)); } catch (e) { /* link */ }
            try { await device.getEndpoint(11).configureReporting('genOnOff', rep('onOff', 0)); } catch (e) { /* link */ }
            try { await device.getEndpoint(13).configureReporting('msRelativeHumidity', rep('measuredValue', 10)); } catch (e) { /* link */ }
            try { await device.getEndpoint(10).configureReporting('genDeviceTempCfg', slow('currentTemperature', 1)); } catch (e) { /* link */ }
            if (!sensors) return;
            const ep14 = device.getEndpoint(14);
            try { await ep14.configureReporting('msTemperatureMeasurement', slow('measuredValue', 20)); } catch (e) { /* link */ }
            try { await ep14.configureReporting('msRelativeHumidity', slow('measuredValue', 100)); } catch (e) { /* link */ }
            try { await ep14.configureReporting('msPressureMeasurement', slow('measuredValue', 1)); } catch (e) { /* link */ }
            // measuredValue is a fraction of one, so 50 ppm of CO2 is 0.00005 — the same units
            // the attribute itself is in, not ppm.
            try { await ep14.configureReporting('msCO2', slow('measuredValue', 0.00005)); } catch (e) { /* link */ }
        },
    ],
});

// What every board has, whatever is plugged into it. Kept as a fragment rather than a whole
// extend list because the endpoint MAP differs (only the Expansion Base can grow EP14) and
// m.deviceEndpoints has to name every endpoint the other extends refer to.
//   - "ZigNode.H2"    -> M5Stack NanoH2 (ESP32-H2): WS2812 + IR + on-board moisture
//   - "ZigNode.C6"    -> Seeed XIAO C6  (ESP32-C6): pump + button + 1 LED only
//   - "ZigNode.C6Exp" -> the same C6 on the Expansion Base
// On the C6 boards the IR-NEC and on-board soil-moisture entities exist but are inert (no IR
// LED, no on-board ADC) — moisture there comes from separate Zigbee sensors.
// m.humidity is deliberately NOT here: the two board families pass it different endpoint lists,
// and declaring it twice would give Home Assistant two humidity_soil entities fighting over one
// attribute.
const sharedExtend = [
    // two On/Off Output endpoints -> state_pump / state_auto (standard cluster)
    m.onOff({endpointNames: ['pump', 'auto'], powerOnBehavior: false, configureReporting: true}),
    m.identify(),
    // Chip temperature on EP10 via genDeviceTempCfg — the cluster that describes the DEVICE
    // rather than a sensed environment, which is exactly what this is. Thermal creep in a
    // sealed enclosure is something to be alerted on, so it gets a native entity.
    m.deviceTemperature(),
];

// Boards that cannot carry the ENV Pro or the Unit ASR: EP14 is absent, and so are the entities
// that would describe it. An endpoint is cached by the coordinator at interview time, so an inert
// one pollutes the device page permanently — unlike an attribute, which can at least read "not
// built in".
const plainExtend = [
    // endpoint map: friendly name -> physical EP number
    m.deviceEndpoints({endpoints: {pump: 10, auto: 11, soil: 13}}),
    ...sharedExtend,
    // soil moisture on EP13, reported as Relative Humidity % (standard cluster)
    m.humidity({endpointNames: ['soil']}),
    // custom 0xFC00 config cluster (numeric-id matching — see note at top)
    zignodeConfigFor(false),
];

// The Expansion Base adds the climate endpoint. Air humidity is a SECOND instance of 0x0405, on
// its own endpoint, which is how one device carries two humidities: soil keeps humidity_soil and
// the air reading arrives as humidity_climate, so nothing that already exists in Home Assistant
// moves. Pressure is read straight out of measuredValue in hPa and CO2 as a fraction of one —
// both are what the library's presets expect, so neither needs a line of conversion here.
const sensorExtend = [
    m.deviceEndpoints({endpoints: {pump: 10, auto: 11, soil: 13, climate: 14}}),
    ...sharedExtend,
    m.temperature({endpointNames: ['climate']}),
    m.humidity({endpointNames: ['soil', 'climate']}),
    m.pressure({endpointNames: ['climate']}),
    // eCO2, not CO2: a metal-oxide film cannot see carbon dioxide at all, it infers it from VOC
    // load. The device class is still right — every eCO2 sensor in the ecosystem reports this way
    // — and the caveat rides on iaq_accuracy, which is why that attribute shipped alongside it.
    m.co2({endpointNames: ['climate']}),
    zignodeConfigFor(true),
];

// `ota: true` is what makes Z2M report supports_ota and show the update button — it is a
// plain definition property, not a modernExtend (verified against zigbee2mqtt 2.12:
// bridge.js computes `supports_ota: !!device.definition.ota`). Images come from a LOCAL
// index; nothing is published anywhere. See docs/OTA.md.
//
// The three boards MUST keep different OTA image types (0x1011 for the H2, 0x1012 for the C6,
// 0x1013 for the C6Exp, see CONFIG_ZIGNODE_OTA_IMAGE_TYPE). A coordinator matches an image by
// manufacturer code + image type alone, so a shared type would let it push an ESP32-C6 image to
// an ESP32-H2.
const definitionH2 = {
    zigbeeModel: ['ZigNode.H2'], // Basic attr 0x0005 (model id) — see zigbee_device.c
    model: 'M5NanoH2-ZigNode',
    vendor: 'ilia-ae',                   // Basic attr 0x0004 (manufacturer name)
    description: 'ESP32-H2 Zigbee node — auto-watering pump + soil moisture, IR NEC',
    extend: plainExtend,
    ota: true,
    meta: {multiEndpoint: true}, // pump/auto share genOnOff on different EPs
};

const definitionC6 = {
    zigbeeModel: ['ZigNode.C6'],
    model: 'ZigNode-C6',
    vendor: 'ilia-ae',
    description: 'Seeed XIAO ESP32-C6 Zigbee node — auto-watering pump; soil moisture via separate Zigbee sensors',
    extend: plainExtend,
    ota: true,
    meta: {multiEndpoint: true},
};

// Same C6 silicon on the Seeed Expansion Base (OLED / buzzer / PCF8563 RTC / microSD). A DISTINCT
// zigbeeModel + OTA image type (0x1013) so Z2M and the OTA server never hand a C6Exp image to a
// bare C6. It is also the only board with the Grove ports for the ENV Pro (BME688) and the Unit
// ASR, which is why it is the only one carrying EP14 and the climate / air-quality / voice
// entities: advertising them elsewhere would put permanently-unavailable entities on a device
// page that can never fill them.
const definitionC6Exp = {
    zigbeeModel: ['ZigNode.C6Exp'],
    model: 'ZigNode-C6Exp',
    vendor: 'ilia-ae',
    description: 'Seeed XIAO ESP32-C6 + Expansion Base Zigbee node — pump + OLED, buzzer, RTC, SD log; '
        + 'optional ENV Pro climate/air quality and Unit ASR voice control',
    extend: sensorExtend,
    ota: true,
    meta: {multiEndpoint: true},
};

module.exports = [definitionH2, definitionC6, definitionC6Exp];
