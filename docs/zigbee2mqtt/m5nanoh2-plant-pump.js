// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Ilia Arestov
//
// Zigbee2MQTT external converter for the M5NanoH2 Plant Pump (ESP32-H2, esp-zigbee-lib 1.6.x).
//
// INSTALL (Zigbee2MQTT >= 2.0):
//   1. Copy this file to  <z2m-data>/external_converters/m5nanoh2-plant-pump.js
//      (external_converters/ is a sibling of configuration.yaml; create it if missing).
//      Z2M >= 2.0 auto-loads every .js in that folder — no configuration.yaml entry needed.
//   2. Restart Zigbee2MQTT.
//   3. Pair the device (see docs/ZIGBEE.md). If it was already paired BEFORE the converter
//      was installed, remove it and re-pair, or trigger "Reconfigure" so the entities appear.
//
// Matches the firmware in main/zigbee_device.c EXACTLY:
//   - Basic identity: manufacturerName "ilia-ae", modelId "M5NanoH2.PlantPump".
//   - Endpoints: pump=10, auto=11, soil=13 (multiEndpoint). Pump mode is the
//     0xFC00 attr 0x0009 (relay/transistor/both), not an endpoint.
//   - Custom config cluster 0xFC00 is a PLAIN custom cluster: the firmware declares its
//     attributes with esp_zb_custom_cluster_add_custom_attr() (no manufacturer framing).
//     Therefore there is NO manufacturerCode anywhere here — reads/writes are plain ZCL.
//   - Soil moisture is reported on EP13 as Relative Humidity Measurement (0x0405); the
//     firmware sends soil% x100 (centi-%RH), which is exactly what humidity() expects
//     (default /100 scaling), so no scale override is needed.

const m = require('zigbee-herdsman-converters/lib/modernExtend');
const {Zcl} = require('zigbee-herdsman');

const D = Zcl.DataType; // UINT8 = 0x20, UINT16 = 0x21, UINT32 = 0x23

// Helper: a read/write config number living on EP10 in the plain custom 0xFC00 cluster.
// No zigbeeCommandOptions/manufacturerCode — the firmware cluster is non-manufacturer-specific.
const cfgNum = (name, attrId, type, description, extra = {}) => m.numeric({
    name,
    cluster: 'plantPumpConfig',
    attribute: {ID: attrId, type},
    description,
    access: 'ALL',              // read + write
    endpointNames: ['pump'],    // 0xFC00 lives on EP10 only
    entityCategory: 'config',
    ...extra,
});

const definition = {
    zigbeeModel: ['M5NanoH2.PlantPump'], // Basic attr 0x0005 (model id) — see zigbee_device.c
    model: 'M5NanoH2-PlantPump',
    vendor: 'ilia-ae',                   // Basic attr 0x0004 (manufacturer name)
    description: 'ESP32-H2 Zigbee plant pump (pump / auto-water + soil moisture, IR NEC)',

    extend: [
        // ---- endpoint map: friendly name -> physical EP number
        m.deviceEndpoints({endpoints: {pump: 10, auto: 11, soil: 13}}),

        // ---- two On/Off Output endpoints -> state_pump / state_auto
        //      (pump mode is now the 0xFC00 attr 0x0009, not an endpoint)
        m.onOff({
            endpointNames: ['pump', 'auto'],
            powerOnBehavior: false, // firmware is boot-safe OFF; no genOnOff 0x4003 attr
            configureReporting: true,
        }),

        // ---- register the PLAIN custom config cluster 0xFC00 (no manufacturerCode)
        m.deviceAddCustomCluster('plantPumpConfig', {
            ID: 0xFC00,
            attributes: {
                maxRuntimeS:   {ID: 0x0000, type: D.UINT16},
                minOffTimeS:   {ID: 0x0001, type: D.UINT16},
                dryThreshold:  {ID: 0x0002, type: D.UINT8},
                wetThreshold:  {ID: 0x0003, type: D.UINT8},
                autoIntervalS: {ID: 0x0004, type: D.UINT32},
                autoDurationS: {ID: 0x0005, type: D.UINT16},
                moistRawAir:   {ID: 0x0006, type: D.UINT16},
                moistRawWater: {ID: 0x0007, type: D.UINT16},
                statusFlags:   {ID: 0x0008, type: D.UINT8},
                pumpMode:      {ID: 0x0009, type: D.UINT8},  // 0=relay,1=transistor,2=both
                irNec:         {ID: 0x000A, type: D.UINT32}, // write (address<<16)|command
                evtlogCount:   {ID: 0x000B, type: D.UINT16}, // R/O: events stored in the ring
                evtlogSelect:  {ID: 0x000C, type: D.UINT16}, // R/W cursor: write index i (0=oldest)
                evtlogEntry:   {ID: 0x000D, type: D.UINT32}, // R/O: (type<<24)|(boot<<16)|arg
                evtlogTime:    {ID: 0x000E, type: D.UINT32}, // R/O: uptime_s of selected event
            },
            commands: {},
            commandsResponse: {},
        }),

        // ---- config numbers (read/write) exposed as HA number entities
        cfgNum('max_runtime_s', 0x0000, D.UINT16, 'Max pump runtime (safety cap)',
            {unit: 's', valueMin: 1, valueMax: 3600}),
        cfgNum('min_off_time_s', 0x0001, D.UINT16, 'Min off/cooldown between runs',
            {unit: 's', valueMin: 0, valueMax: 3600}),
        cfgNum('dry_threshold_pct', 0x0002, D.UINT8, 'Start auto-water below this soil %',
            {unit: '%', valueMin: 0, valueMax: 100}),
        cfgNum('wet_threshold_pct', 0x0003, D.UINT8, 'Stop auto-water above this soil %',
            {unit: '%', valueMin: 0, valueMax: 100}),
        cfgNum('auto_interval_s', 0x0004, D.UINT32, 'Interval between auto-water cycles',
            {unit: 's', valueMin: 0, valueMax: 604800}),
        cfgNum('auto_duration_s', 0x0005, D.UINT16, 'Auto-water pulse duration',
            {unit: 's', valueMin: 0, valueMax: 3600}),
        cfgNum('moist_raw_air', 0x0006, D.UINT16, 'Dry (air) ADC calibration point',
            {entityCategory: 'config', valueMin: 0, valueMax: 4095}),
        cfgNum('moist_raw_water', 0x0007, D.UINT16, 'Wet (water) ADC calibration point',
            {entityCategory: 'config', valueMin: 0, valueMax: 4095}),

        // ---- read-only status flags bitmask (EP10, attr 0x0008)
        m.numeric({
            name: 'status_flags',
            cluster: 'plantPumpConfig',
            attribute: {ID: 0x0008, type: D.UINT8},
            description: 'Pump status flags bitmask (maxrun/cooldown/dryrun/...)',
            access: 'STATE_GET', // read-only diagnostic
            endpointNames: ['pump'],
            entityCategory: 'diagnostic',
        }),

        // ---- pump mode select (EP10, attr 0x0009, read/write enum)
        //      0=relay (G2 only), 1=transistor (G1 only), 2=both (G1+G2 together, default).
        //      In BOTH there is no free Grove pin, so the moisture sensor is auto-disabled.
        m.enumLookup({
            name: 'pump_mode',
            cluster: 'plantPumpConfig',
            attribute: {ID: 0x0009, type: D.UINT8},
            lookup: {relay: 0, transistor: 1, both: 2},
            description: 'Pump driver: relay (G2), transistor (G1), or both (default; moisture off)',
            access: 'ALL', // read + write
            endpointNames: ['pump'],
            entityCategory: 'config',
        }),

        // ---- IR NEC transmit (EP10, attr 0x000A, write to send one NEC frame)
        //      Write (address << 16) | command; the firmware pulses the GPIO3 IR LED.
        cfgNum('ir_nec', 0x000A, D.UINT32,
            'Transmit an IR NEC frame: write (address << 16) | command',
            {valueMin: 0, valueMax: 4294967295}),

        // ---- persistent event log (EP10, attrs 0x000B..0x000E) — a CURSOR readout.
        //      Write evtlog_select = i (0 = oldest); the firmware refreshes evtlog_count /
        //      evtlog_entry / evtlog_time so HA reads them back for that event. Unpack
        //      evtlog_entry as (type << 24) | (boot << 16) | arg; evtlog_time is uptime_s.
        m.numeric({
            name: 'evtlog_select',
            cluster: 'plantPumpConfig',
            attribute: {ID: 0x000C, type: D.UINT16},
            description: 'Event-log cursor: write index i (0 = oldest) to select an event',
            access: 'ALL',              // read + write
            endpointNames: ['pump'],
            entityCategory: 'config',   // settable -> must be config, not diagnostic (Z2M 2.x rule)
            valueMin: 0,
            valueMax: 1024,
        }),
        m.numeric({
            name: 'evtlog_count',
            cluster: 'plantPumpConfig',
            attribute: {ID: 0x000B, type: D.UINT16},
            description: 'Number of events stored in the persistent event ring',
            access: 'STATE_GET',        // read-only diagnostic
            endpointNames: ['pump'],
            entityCategory: 'diagnostic',
        }),
        m.numeric({
            name: 'evtlog_entry',
            cluster: 'plantPumpConfig',
            attribute: {ID: 0x000D, type: D.UINT32},
            description: 'Packed selected event = (type << 24) | (boot << 16) | arg',
            access: 'STATE_GET',        // read-only diagnostic
            endpointNames: ['pump'],
            entityCategory: 'diagnostic',
        }),
        m.numeric({
            name: 'evtlog_time',
            cluster: 'plantPumpConfig',
            attribute: {ID: 0x000E, type: D.UINT32},
            description: 'Uptime (s) of the selected event',
            access: 'STATE_GET',        // read-only diagnostic
            endpointNames: ['pump'],
            entityCategory: 'diagnostic',
        }),

        // ---- soil moisture on EP13, reported by firmware as Relative Humidity % (x100)
        m.humidity({endpointNames: ['soil']}),

        m.identify(),
    ],

    meta: {multiEndpoint: true}, // REQUIRED: pump/auto share genOnOff on different EPs
};

module.exports = definition;
