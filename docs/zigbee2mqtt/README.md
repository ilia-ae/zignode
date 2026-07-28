<!-- SPDX-License-Identifier: MIT · Copyright (c) 2026 Ilia Arestov <code@ilia.ae> -->
# Zigbee2MQTT integration

This folder is everything Z2M needs for a ZigNode: the **external converter**, the **device icons**,
and an **OTA index** template.

| File | What it is |
|:--|:--|
| [`zignode.js`](zignode.js) | The external converter — all three board variants in one file. |
| `icon-h2.png` · `icon-c6.png` · `icon-c6exp.png` | Device icons for the Z2M frontend (512×512). |
| [`ota-index.json`](ota-index.json) | Template for a **local** OTA index, if you self-host firmware updates. |

## Requirements

Z2M needs an **MQTT broker** (Mosquitto is the usual choice — the Home Assistant *Mosquitto broker*
add-on works) and a **Zigbee 3.0 coordinator**. See the root [README](../../README.md#what-else-you-need).

## 1 · Install the converter

Copy `zignode.js` into your Z2M data directory and point the config at it.

```sh
# Home Assistant add-on layout
cp zignode.js /config/zigbee2mqtt/external_converters/
```

For Z2M **2.x**, `external_converters/` is picked up automatically. On older versions, add it to
`configuration.yaml` explicitly:

```yaml
external_converters:
  - external_converters/zignode.js
```

Restart Z2M and watch the log — you should see the definitions register with no errors:

```sh
# HA add-on
ha addons restart 45df7312_zigbee2mqtt
# or watch the bridge topic
mosquitto_sub -h <broker> -u <user> -P <pass> -t zigbee2mqtt/bridge/event
```

## 2 · Pair the device

Put the coordinator into permit-join, then power on a freshly-flashed node (or long-press the button
≥3 s to factory-reset and re-join). The `modelId` decides which definition Z2M applies:

| `modelId` | Board | OTA image type |
|:--|:--|:--|
| `ZigNode.H2` | M5Stack NanoH2 (ESP32-H2) | `0x1011` |
| `ZigNode.C6` | Seeed XIAO ESP32-C6 | `0x1012` |
| `ZigNode.C6Exp` | XIAO C6 + Expansion Base | `0x1013` |

> **Upgrading from `plant_pump` (v1.x)?** The `modelId` changed in v2.0.0
> (`M5NanoH2.PlantPump` → `ZigNode.H2`, etc.). After the OTA, **re-interview** the device
> (*Device → Reconfigure/Re-interview*) so Z2M picks up the new definition, or it will keep showing
> the old one.

## 3 · Set the device icon

Z2M only ships images for devices in its own database, so a custom converter shows a generic
placeholder until you set an icon. Copy the icon for your board into the Z2M data directory:

```sh
mkdir -p /config/zigbee2mqtt/device_icons
cp icon-c6exp.png /config/zigbee2mqtt/device_icons/zignode.png
```

Then set it on the device — either in `configuration.yaml`:

```yaml
devices:
  '0x0011223344556677':
    friendly_name: ZigNode
    icon: device_icons/zignode.png
```

…or over MQTT without editing files:

```sh
mosquitto_pub -h <broker> -u <user> -P <pass> \
  -t zigbee2mqtt/bridge/request/device/options \
  -m '{"id":"ZigNode","options":{"icon":"device_icons/zignode.png"}}'
```

> **Gotcha:** re-pairing a device (as opposed to re-interviewing) silently clears the `icon`
> option — re-apply it after a re-pair.

## 4 · Reporting & the `0xFC00` cluster

The converter registers the `0xFC00` config cluster under **both** its numeric id and the string
`"64512"`. That is deliberate: when herdsman has not resolved a custom cluster's name it renders it
as the *string* `"64512"`, and Z2M's `fromZigbee` filter is a strict `c.cluster === msg.cluster`, so
a numeric-only registration silently never matches. Don't "clean that up".

The converter also sets explicit `configureReporting` intervals — Z2M's configure overrides any
interval the firmware requests. If reports stop after a power cycle, run **Reconfigure** once: the
report binding is what the device lost, not the configuration.

Attribute reference: **[../ZIGBEE.md](../ZIGBEE.md)**.

## 5 · OTA (optional)

`ota-index.json` is a template for hosting your own firmware index; see **[../OTA.md](../OTA.md)**.
Keep the image types in the table above distinct — a coordinator matches an image by manufacturer
code **+ image type** alone, so a shared type would happily push an ESP32-C6 image onto an ESP32-H2.

On the C6 you can skip Zigbee OTA entirely and upload the `.bin` in the **web panel**
(`http://zignode.local/`), which streams it into the inactive slot and verifies its SHA-256.
