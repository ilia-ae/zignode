// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Ilia Arestov
//
// Zigbee2MQTT external converter for the M5NanoH2 Plant Pump (ESP32-H2, esp-zigbee-lib 1.6.x).
//
// INSTALL (Zigbee2MQTT >= 2.0):
//   1. Copy this file to  <z2m-data>/external_converters/m5nanoh2-plant-pump.js
//   2. Restart Zigbee2MQTT, then pair (or Reconfigure) the device.
//
// Matches the firmware in main/zigbee_device.c EXACTLY:
//   - Basic identity: manufacturerName "ilia-ae", modelId "M5NanoH2.PlantPump".
//   - Endpoints: pump=10, auto=11, soil=13 (multiEndpoint).
//   - Standard clusters (genOnOff on EP10/EP11, Relative Humidity on EP13, Identify) are
//     handled by modernExtend — they decode fine.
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
const T = {U8: 0x20, U16: 0x21, U32: 0x23};

// The plain config attributes on EP10 / cluster 0xFC00. `pump_mode` (0x0009) is an enum and
// is handled separately below. Access: ALL = read+write, STATE_GET = read-only (diagnostic),
// SET = write-only (command-style).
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
    {prop: 'ir_nec',           id: 0x000A, type: T.U32, access: 'SET', cat: 'config', min: 0, max: 4294967295, desc: 'Transmit an IR NEC frame: write (address << 16) | command'},
    {prop: 'evtlog_count',     id: 0x000B, type: T.U16, access: 'STATE_GET', cat: 'diagnostic', desc: 'Number of events stored in the persistent event ring'},
    {prop: 'evtlog_select',    id: 0x000C, type: T.U16, access: 'ALL', cat: 'config', min: 0, max: 1024, desc: 'Event-log cursor: write index i (0 = oldest) to select an event'},
    {prop: 'evtlog_entry',     id: 0x000D, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', desc: 'Packed selected event = (type << 24) | (boot << 16) | arg'},
    {prop: 'evtlog_time',      id: 0x000E, type: T.U32, access: 'STATE_GET', cat: 'diagnostic', desc: 'Uptime (s) of the selected event'},
];

const PUMP_MODE_ID = 0x0009;
const PUMP_MODE_LOOKUP = {relay: 0, transistor: 1, both: 2};
const PUMP_MODE_REVERSE = {0: 'relay', 1: 'transistor', 2: 'both'};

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
    }
    return result;
};
const fzPumpConfig = {cluster: CLUSTER, type: ['readResponse', 'attributeReport'], convert: convertPumpConfig};
const fzPumpConfigStr = {cluster: String(CLUSTER), type: ['readResponse', 'attributeReport'], convert: convertPumpConfig};

// ---- toZigbee: write/read the plain 0xFC00 cluster by numeric ids ----
const writableKeys = ATTRS.filter((a) => a.access === 'ALL' || a.access === 'SET').map((a) => a.prop);
const readableKeys = ATTRS.filter((a) => a.access === 'ALL' || a.access === 'STATE_GET').map((a) => a.prop);

const tzPumpConfig = {
    key: [...new Set([...writableKeys, ...readableKeys, 'pump_mode'])],
    convertSet: async (entity, key, value, meta) => {
        const ep = meta.device.getEndpoint(PUMP_EP);
        if (key === 'pump_mode') {
            const v = PUMP_MODE_LOOKUP[value];
            if (v === undefined) throw new Error(`pump_mode must be one of ${Object.keys(PUMP_MODE_LOOKUP)}`);
            await ep.write(CLUSTER, {[PUMP_MODE_ID]: {value: v, type: T.U8}});
            return {state: {pump_mode: value}};
        }
        const a = byProp[key];
        if (!a || (a.access !== 'ALL' && a.access !== 'SET')) return; // read-only -> nothing to write
        const num = Number(value);
        await ep.write(CLUSTER, {[a.id]: {value: num, type: a.type}});
        // ir_nec is a transient command; don't echo a stale value back to state
        return a.prop === 'ir_nec' ? {state: {}} : {state: {[key]: num}};
    },
    convertGet: async (entity, key, meta) => {
        const ep = meta.device.getEndpoint(PUMP_EP);
        if (key === 'pump_mode') { await ep.read(CLUSTER, [PUMP_MODE_ID]); return; }
        const a = byProp[key];
        if (a && a.access !== 'SET') await ep.read(CLUSTER, [a.id]);
    },
};

// ---- exposes for the 0xFC00 entities ----
const configExposes = ATTRS.map((a) => {
    let x = e.numeric(a.prop, ea[a.access]).withDescription(a.desc);
    if (a.unit !== undefined) x = x.withUnit(a.unit);
    if (a.min !== undefined) x = x.withValueMin(a.min);
    if (a.max !== undefined) x = x.withValueMax(a.max);
    if (a.cat) x = x.withCategory(a.cat);
    return x;
});
configExposes.push(
    e.enum('pump_mode', ea.ALL, Object.keys(PUMP_MODE_LOOKUP))
        .withDescription('Pump driver: relay (G2), transistor (G1), or both (default; moisture off)')
        .withCategory('config'),
);

// ---- the plain-custom-cluster part as a self-contained modernExtend ----
const plantPumpConfig = {
    isModernExtend: true,
    fromZigbee: [fzPumpConfig, fzPumpConfigStr],
    toZigbee: [tzPumpConfig],
    exposes: configExposes,
    configure: [
        async (device) => {
            // Read initial values by NUMERIC cluster id — no name lookup, so this can never
            // throw "has no input cluster". Tolerant: a slow link shouldn't fail the interview.
            try {
                const ep = device.getEndpoint(PUMP_EP);
                const ids = ATTRS.filter((a) => a.access !== 'SET').map((a) => a.id).concat([PUMP_MODE_ID]);
                await ep.read(CLUSTER, ids);
            } catch (e) { /* best-effort; entities still work on demand */ }
        },
        // Report cadence. This device is a mains ROUTER (never sleeps), so a fast heartbeat is
        // free. Z2M's own configureReporting overrides any firmware interval, so we set it here
        // (also tunable without reflashing). max 15 s heartbeat + report on change. onOff on
        // EP10 (pump) + EP11 (auto); soil humidity on EP13.
        async (device) => {
            const rep = (attribute, reportableChange) => ([{
                attribute, minimumReportInterval: 1, maximumReportInterval: 15, reportableChange,
            }]);
            try { await device.getEndpoint(10).configureReporting('genOnOff', rep('onOff', 0)); } catch (e) { /* link */ }
            try { await device.getEndpoint(11).configureReporting('genOnOff', rep('onOff', 0)); } catch (e) { /* link */ }
            try { await device.getEndpoint(13).configureReporting('msRelativeHumidity', rep('measuredValue', 10)); } catch (e) { /* link */ }
        },
    ],
};

// Both board variants speak the IDENTICAL Zigbee model — same endpoints (pump=10,
// auto=11, soil=13) and the same 0xFC00 config cluster — so they share one extend list.
// They differ only in the Basic modelId (0x0005), which lets Z2M tell them apart:
//   - "M5NanoH2.PlantPump" -> M5Stack NanoH2  (ESP32-H2): WS2812 + IR + on-board moisture
//   - "PlantPump.C6"       -> Seeed XIAO C6   (ESP32-C6): pump + button + 1 LED only.
// On the C6 the IR-NEC and on-board soil-moisture entities exist but are inert (no IR LED,
// no on-board ADC) — moisture there comes from separate Zigbee sensors.
const commonExtend = [
    // endpoint map: friendly name -> physical EP number
    m.deviceEndpoints({endpoints: {pump: 10, auto: 11, soil: 13}}),
    // two On/Off Output endpoints -> state_pump / state_auto (standard cluster)
    m.onOff({endpointNames: ['pump', 'auto'], powerOnBehavior: false, configureReporting: true}),
    // soil moisture on EP13, reported as Relative Humidity % (standard cluster)
    m.humidity({endpointNames: ['soil']}),
    m.identify(),
    // custom 0xFC00 config cluster (numeric-id matching — see note at top)
    plantPumpConfig,
];

const definitionH2 = {
    zigbeeModel: ['M5NanoH2.PlantPump'], // Basic attr 0x0005 (model id) — see zigbee_device.c
    model: 'M5NanoH2-PlantPump',
    vendor: 'ilia-ae',                   // Basic attr 0x0004 (manufacturer name)
    description: 'ESP32-H2 Zigbee plant pump (pump / auto-water + soil moisture, IR NEC)',
    extend: commonExtend,
    meta: {multiEndpoint: true}, // pump/auto share genOnOff on different EPs
};

const definitionC6 = {
    zigbeeModel: ['PlantPump.C6'],
    model: 'PlantPump-C6',
    vendor: 'ilia-ae',
    description: 'Seeed XIAO ESP32-C6 Zigbee plant pump (pump / auto-water; soil moisture via separate Zigbee sensors)',
    extend: commonExtend,
    meta: {multiEndpoint: true},
};

module.exports = [definitionH2, definitionC6];
