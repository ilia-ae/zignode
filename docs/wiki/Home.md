# ZigNode

A modular Zigbee/Wi-Fi node for ESP32-C6 and ESP32-H2. It started as a plant waterer and the pump is
still the thing it protects most carefully, but the firmware is a **module registry**: peripherals
register themselves, the core knows nothing about them, and adding one never edits the core.

> **Why these pages exist outside the repo's `docs/`**
> `docs/` is the reference — exhaustive, versioned with the code, aimed at somebody changing it.
> These pages are task-shaped: *I have this hardware in my hand, what do I do.* Where they overlap,
> `docs/` wins on detail and these win on getting started.

## Start here

| you want to | go to |
|---|---|
| build and flash for your board | **[[Building]]** |
| wire up a board or an add-on unit | **[[Hardware]]** |
| talk to it | **[[Voice-Control]]** |
| understand the IAQ / eCO₂ numbers | **[[Air-Quality]]** |
| something is silently not working | **[[Troubleshooting]]** |

## What it does

- **Watering engine** — a rule table (time of day, interval, moisture threshold, on demand) with
  pulse and soak-loop actions, daily budgets, and fail-closed behaviour on stale sensor data.
- **Zigbee** — joins as a router, exposes the pump and the rule table, and takes firmware updates
  over the air. Zigbee2MQTT converter included.
- **Wi-Fi** — a *maintenance window* rather than a permanent station, opening a local web panel with
  the full rule editor, event log and local OTA (SHA-256 verified before it commits).
- **On-device UI** — a 128×64 OLED with a paged dashboard driven by a scroll wheel, where a press
  does whatever the page in front of you implies.
- **Offline voice** — 42 English words recognised entirely on-device, nothing leaving the network.
- **Climate and air quality** — temperature, humidity, pressure, and openly-derived IAQ / eCO₂ / bVOC.

## The one design rule worth knowing

**Nothing may report success it has not verified.** It shows up everywhere in this codebase and it is
not a style preference — it is the lesson of every bug that took a day to find here. A sensor that
answers is not a sensor that is calibrated; a page that returns HTTP 200 is not a page whose script
parsed; a build that compiles a module is not a build where that module's config symbol exists.

So: values carry an accuracy flag, a probe distinguishes *which* wire is wrong, and a check that
cannot fail is treated as a bug in the check. **[[Troubleshooting]]** is mostly a catalogue of the
times that rule was learned the hard way.

## Licence

MIT, including the firmware and the Zigbee2MQTT converter. Bosch's BME68x sensor API is vendored
under `components/zignode/src/vendor/bme68x/` and is BSD-3-Clause — see [[Air-Quality]] for why it is
vendored and what deliberately is not.
