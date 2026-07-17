<!-- SPDX-License-Identifier: MIT
     Copyright (c) 2026 Ilia Arestov -->

# Matter-over-Thread — alternative firmware path (roadmap / how-to)

> **This is not the shipped firmware.** The M5NanoH2 plant pump ships as a
> **Zigbee Router** built with the classic `esp_zb_*` API (see `docs/DESIGN.md`,
> `docs/REUSE.md`). That is the deliberate default per the project owner's choice.
> This document describes how the *same hardware* could instead run **Matter over
> Thread** — as a separate, opt-in build — and what would be reused verbatim vs.
> rewritten. Nothing here is compiled by the default build.

---

## 1. Why it is a *separate* firmware, never concurrent

The ESP32-H2 has exactly **one IEEE 802.15.4 radio** and **no Wi-Fi** (BLE 5 +
802.15.4 only — `DESIGN.md §1`). Zigbee 3.0 and Thread are two different network
stacks that both drive that single 802.15.4 PHY, and a single-chip firmware runs
**one 802.15.4 network stack at a time**:

- **Zigbee firmware** = `esp-zigbee-lib` (the classic `esp_zb_*` stack) owns the radio.
- **Matter firmware** = OpenThread + Matter (connectedhomeip) owns the radio.

They are **mutually exclusive**. There is no supported way to run the Zigbee stack
and Thread/Matter concurrently on one H2. So Matter is not a runtime toggle or a
second endpoint — it is a **completely different binary** built from a different
SDK. You flash Zigbee *or* Matter, then commission the device into that one
ecosystem. Switching ecosystems later = reflash.

(Matter over Wi-Fi is a non-starter here: the H2 has no Wi-Fi. On this board,
"Matter" always means "Matter over Thread".)

---

## 2. Which Matter device type models a pump

Matter has first-class device types for exactly this. Both are already supported
by the locally-cloned SDK (`~/CODE/esp-matter`, `release-v1.4.2` — see its
`SUPPORTED_DEVICE_TYPES.md`, which lists both **Pump** and **Water Valve**):

| Device type | ID | Ver | Core cluster(s) | Best fit | esp-matter endpoint |
|---|---|---|---|---|---|
| **Pump** | `0x0303` | 3 | On/Off `0x0006` + **Pump Configuration and Control `0x0200`** | A pump you switch **on/off** (our exact use case — a DC/relay-driven water pump). | `esp_matter::endpoint::pump` |
| **Water Valve** | `0x0042` | 1 | **Valve Configuration and Control `0x0081`** (Open/Close, `CurrentState`/`TargetState`; Matter **1.2+**) | A solenoid/valve on a pressurized line — *open/close* rather than pump on/off. | `esp_matter::endpoint::water_valve` |
| (Pump Controller | `0x0304` | 4 | Pump Config as **client** | The *controller* that commands a pump — i.e. a hub, **not** our device. | `esp_matter::endpoint::pump_controller` |

Verified against `~/CODE/esp-matter/components/esp_matter/data_model/esp_matter_endpoint.h`
(`ESP_MATTER_PUMP_DEVICE_TYPE_ID 0x0303`, `ESP_MATTER_WATER_VALVE_DEVICE_TYPE_ID 0x0042`)
and `esp_matter_cluster.cpp` (`PumpConfigurationAndControl::Id`,
`ValveConfigurationAndControl::Id`).

**Recommendation for this project: the Pump device type (`0x0303`).** It carries a
mandatory **On/Off** cluster, which is a clean 1:1 with our existing `pump_set(bool)`
choke-point. The **Pump Configuration and Control** cluster (`0x0200`) then supplies
the standardized status/config surface (operation mode, running status, capacity
hints). Choose **Water Valve** (`0x0042`) only if the hardware is actually a valve
on a pressurized feed — its model is *Open/Close* commands, so the choke-point
would hang off the command callback and `TargetState`, not an On/Off attribute
write (verify command names against the esp-matter valve headers before coding).

> Ecosystem caveat: On/Off is universally rendered (every controller shows the
> device as a switch/outlet you can toggle). The richer **Pump Config** /
> **Valve Config** attributes are newer and unevenly surfaced in phone apps —
> Apple Home / Google Home may present a Pump simply as a switch, while Home
> Assistant exposes the full cluster. Plan the UX around On/Off + HA for the rest.

---

## 3. What we keep vs. what we swap

The whole point of the `pump_control` choke-point architecture (`DESIGN.md §2`) is
that **the safety and I/O layer is stack-agnostic**. None of it knows or cares
whether the command arrived over Zigbee or Matter. So the Matter build reuses the
domain code essentially untouched and only replaces the networking module:

| Module | Matter build |
|---|---|
| `pump_control.[ch]` | **Reuse as-is.** `pump_set()` / `pump_run_for()` / mode / max-runtime / min-off / dry-run / flags are pure GPIO + `esp_timer`. Matter calls the same choke-point Zigbee does. |
| `moisture.[ch]` | **Reuse as-is.** ADC oneshot, free-pin selection, calibration — no radio dependency. |
| `scheduler.[ch]` | **Reuse as-is.** Interval auto-watering gated by moisture + pump safety. |
| `status_led.[ch]` | **Reuse as-is** (LED state enum is generic; map Matter commissioning states onto `LED_STATE_JOINING` etc.). |
| `button.[ch]` | **Reuse as-is** (short=toggle pump / double=auto / long=factory-reset). Wire long-press to Matter factory reset instead of `zigbee_factory_reset()`. |
| `nvs_store.[ch]` | **Reuse the `pump_settings_t` blob as-is.** (Matter keeps its own fabric/ACL data in separate NVS namespaces; no collision.) |
| `board_pins.h`, `app_config.h` | **Reuse as-is.** |
| **`zigbee_device.[ch]`** | **Replace with `matter_device.cpp` / `.h`.** This is the only real new file: create the Matter node + Pump endpoint, register the attribute-update callback, and route On/Off → `pump_set()`. |
| `app_main.c` | **Keep the boot-safe order.** `pump_control_init()` stays the first call; only step 9 (`zigbee_device_start()`) becomes the Matter bring-up (`esp_matter::start()`), and the whole TU compiles as C++ (or keeps `app_main` in C and calls a `matter_device_start()` wrapper — see §7 risk note). |

Net: **one file swapped**, everything else identical. That is the payoff of the
choke-point design.

---

## 4. The on/off → pump choke-point mapping

In the Zigbee firmware, an On/Off write to EP10 lands in
`esp_zb_core_action_handler` and is dispatched to `pump_set()`. In esp-matter the
equivalent is the **node attribute-update callback**. esp-matter's own `light`
example (`~/CODE/esp-matter/examples/light`, Public-Domain/CC0) shows the exact
pattern to adapt:

```c
// matter_device.cpp — the Matter analog of our Zigbee action handler.
// Public-Domain pattern adapted from esp-matter/examples/light (app_main.cpp +
// app_driver.cpp). Only the driver dispatch differs: OnOff -> our pump_set().

static esp_err_t on_attribute_update(attribute::callback_type_t type,
                                     uint16_t endpoint_id, uint32_t cluster_id,
                                     uint32_t attribute_id,
                                     esp_matter_attr_val_t *val, void *priv)
{
    if (type == PRE_UPDATE && endpoint_id == s_pump_endpoint_id) {
        if (cluster_id == OnOff::Id &&
            attribute_id == OnOff::Attributes::OnOff::Id) {
            // THE choke-point. Same safety/mutex/watchdog as the Zigbee build.
            return pump_set(val->val.b) == ESP_OK ? ESP_OK : ESP_FAIL;
        }
        // (Pump Configuration and Control 0x0200 attrs -> settings + nvs_store,
        //  the Matter analog of our 0xFC00 custom-cluster writes.)
    }
    return ESP_OK;
}
```

And the reverse direction (device-initiated changes: button press, scheduler,
max-runtime cutoff) mirrors `zigbee_report_pump()` — instead of
`esp_zb_zcl_set_attribute_val()` you call esp-matter's
`attribute::update(endpoint_id, OnOff::Id, OnOff::Attributes::OnOff::Id, &val)`
so the controller sees the new state. Register the same `on_pump_state` callback
from `app_main.c`; only the "report up" implementation changes.

---

## 5. Building the Pump endpoint (esp-matter API sketch)

esp-matter provides a ready-made Pump device type, so the endpoint is a few lines.
Adapted from the `light` example's `extended_color_light::create(...)`, swapping in
the pump namespace (signatures verified in `esp_matter_endpoint.h`):

```c
using namespace esp_matter;
using namespace esp_matter::endpoint;

node::config_t node_config;
node_t *node = node::create(&node_config, on_attribute_update, on_identify);

// Pump device type 0x0303 = On/Off + Pump Configuration and Control (0x0200).
// config() optionally takes (max_pressure, max_speed, max_flow) — all nullable.
pump::config_t pump_config;
pump_config.on_off.on_off = false;                 // boot-safe OFF, matches DESIGN §2
endpoint_t *ep = pump::create(node, &pump_config, ENDPOINT_FLAG_NONE, /*priv*/ NULL);
s_pump_endpoint_id = endpoint::get_id(ep);

#if CHIP_DEVICE_CONFIG_ENABLE_THREAD
esp_openthread_platform_config_t ot = {
    .radio_config = ESP_OPENTHREAD_DEFAULT_RADIO_CONFIG(),   // the 802.15.4 radio
    .host_config  = ESP_OPENTHREAD_DEFAULT_HOST_CONFIG(),
    .port_config  = ESP_OPENTHREAD_DEFAULT_PORT_CONFIG(),
};
set_openthread_platform_config(&ot);
#endif

esp_matter::start(on_matter_event);                // brings up Thread + Matter
```

For a **soil-moisture** readout, add a second endpoint from esp-matter's
`humidity_sensor` (or a temperature/flow sensor) device type — the direct analog of
our Zigbee EP13 (Relative Humidity). Auto-water could be an extra On/Off endpoint
(exactly as EP11 is in the Zigbee build), and the pump-drive mode a config attribute
(as our `0x0009 pump_mode` is) or the Pump Config cluster's OperationMode. Keep endpoint
count modest — H2 RAM is tight.

The custom Zigbee config cluster **`0xFC00`** (attrs 0x0000–0x000A: max-runtime,
thresholds, calibration, status flags, pump mode, IR NEC) has no verbatim Matter equivalent. Two
options: (a) map what fits onto the standard **Pump Configuration and Control**
attributes (operation mode / running status), and keep the rest as
manufacturer-specific attributes — but note phone apps ignore custom clusters; or
(b) leave configuration to Home Assistant and expose only On/Off + moisture over
Matter. Option (b) is the pragmatic default.

---

## 6. Build & flash

esp-matter is already cloned at **`~/CODE/esp-matter` (`release-v1.4.2`)**, with
`connectedhomeip` as its submodule. That release **recommends ESP-IDF v5.4.1** —
the same v5.4 line the Zigbee firmware already uses (double-check the exact IDF
commit; Matter is stricter than the Zigbee build about IDF version, see §7).

```bash
# one-time: install esp-matter's toolchain + build connectedhomeip host tools
cd ~/CODE/esp-matter
git submodule update --init --depth 1      # pulls connectedhomeip if not present
./install.sh                               # resolves CHIP deps (long, ~GBs)

# every shell: source IDF first, then esp-matter
source ~/esp/esp-idf/export.sh             # or wherever your IDF v5.4.x lives
source ~/CODE/esp-matter/export.sh

# build the Matter pump firmware (a NEW project, not this repo's default build)
cd <matter-pump-project>                   # e.g. a copy of esp-matter/examples/light
                                           # re-skinned as a pump, or a fresh esp-matter app
idf.py set-target esp32h2
idf.py build
idf.py -p <port> flash monitor
```

The fastest bootstrap is to **copy `esp-matter/examples/light`** (Public-Domain/CC0),
keep its `sdkconfig.defaults.esp32h2` (Thread enabled, BLE-commissioning on),
replace the light endpoint with `pump::create(...)`, and drop in `pump_control.c`
et al. from this repo.

**Flash/partitions:** use the **esp-matter example's `partitions.csv`**, not this
repo's dual-OTA `ota_0/ota_1` layout. Matter needs a factory/DAC partition and its
own NVS; on a 4 MB H2 the Matter + OpenThread image is large, so the Matter example
typically ships a single-OTA (or no-OTA) table. Do not reuse our Zigbee partition
table verbatim.

---

## 7. Commissioning & ecosystems

**Commissioning is BLE → Thread**, exactly the flow esp-matter's docs describe:

1. The device advertises over **BLE** on power-up (uncommissioned).
2. The commissioner (phone app or `chip-tool`) connects over BLE, authenticates
   with the onboarding passcode/discriminator (or scans the QR / Matter setup code),
   then hands the device Thread network credentials (the operational dataset).
3. The device joins **Thread**, BLE is torn down, and it operates over 802.15.4.

`chip-tool` example (test onboarding payload — passcode `20202021`,
discriminator `3840`):

```
chip-tool pairing ble-thread <node-id> hex:<thread-operational-dataset> 20202021 3840
```

**A Thread Border Router is required** for any controller to reach the device
(the H2 is a Thread end/router node, not a border router). Options:
- **Apple Home** — Apple TV 4K / HomePod mini act as the Thread BR; commission with the iOS Home app.
- **Google Home** — Nest Hub (2nd gen) / Nest Wifi Pro as Thread BR; commission with the Google Home app.
- **Amazon Alexa** — recent Echo devices as Thread BR.
- **Home Assistant** — the **Matter** integration (`python-matter-server`) + a Thread BR
  (Home Assistant SkyConnect/Connect ZBT-1 running the OpenThread RCP firmware, or an
  external OTBR). HA has the **broadest device-type coverage** — it will expose the full
  Pump / moisture cluster surface where Apple/Google may only show On/Off.

Because Matter is multi-admin, the same device can be shared into several of these
at once after initial commissioning.

**Production note (not needed for dev/testing):** shipping a real Matter product
requires a CSA-issued **DAC** with a real **VID/PID** and a **Certification
Declaration**. The esp-matter examples ship *test* DACs and a test CD — fine on your
own Thread network and for HA, but Apple/Google will show an "uncertified device"
warning. Real certification = CSA membership + Espressif's factory-data / secure-cert
DAC provider (see the `#ifdef CONFIG_..._DAC_PROVIDER` blocks in the light example).

---

## 8. Open risks to double-check before committing to this path

- **C vs C++ linkage.** esp-matter is C++; our module headers (`pump_control.h`
  etc.) are plain C with **no `extern "C"` guards**. Calling them from
  `matter_device.cpp` means either adding `extern "C" { }` guards to those headers,
  or wrapping the includes in the `.cpp`. Trivial, but do it deliberately.
- **IDF version pin.** esp-matter `release-v1.4.2` wants IDF **v5.4.1**; confirm the
  exact IDF commit matches (Matter/CHIP breaks on version drift far more readily than
  the Zigbee build). Keep a *separate* IDF checkout/export if the Zigbee build is
  pinned to a different v5.4.x.
- **4 MB flash / RAM headroom.** Matter + OpenThread is much heavier than the Zigbee
  image. Validate it fits the H2's 4 MB flash and 320 KB SRAM with your chosen
  endpoint set before adding moisture/auto/mode endpoints. Trim endpoints if tight.
- **Radio config default.** `ESP_OPENTHREAD_DEFAULT_RADIO_CONFIG()` assumes the native
  802.15.4 radio (correct for H2 single-chip). Do **not** enable the RCP/UART radio
  path — that is for host-SoC setups, not this board.
- **Custom-cluster parity loss.** The `0xFC00` config surface does not map 1:1 to
  Matter; expect to relocate most tuning to Home Assistant (§5, option b).

---

## Bottom line

Matter over Thread is a **viable alternative firmware** for this exact board and a
clean fit (Pump device type `0x0303`, On/Off → our existing `pump_set()`
choke-point, everything but `zigbee_device.c` reused). But it is a **separate
build on a mutually-exclusive radio**, documented here as a roadmap only.
**Zigbee remains the shipped default** per the project owner's choice
(`DESIGN.md`), and nothing in this file is part of the default build.
