<!-- SPDX-License-Identifier: MIT · Copyright (c) 2026 Ilia Arestov <code@ilia.ae> -->
# Boards

Board selection is **decoupled from the chip target** (`CONFIG_ZIGNODE_BOARD_*`, a Kconfig
`choice`), because one chip can host more than one board — a bare Seeed XIAO ESP32-C6 and the same
C6 on the Expansion Base are both `esp32c6`. The default tracks the target, so a plain
`idf.py set-target` still picks the obvious board.

## Building a board

```sh
tools/build_board.sh xiao_c6_exp        # one board, into build.xiao_c6_exp/
tools/build_board.sh all                # all three, sequentially (see note)
```

`build_board.sh` builds into an isolated `build.<board>/` with its own `sdkconfig`, so it never
disturbs your working `build/` or its Wi-Fi credentials. **Profiles must be built one at a time**:
two `idf.py` builds for different chip targets running at once corrupt the shared
`managed_components/` (the component manager rewrites it per target). `all` is sequential for this
reason.

To develop against a board in your main `build/` instead, select it in `menuconfig`
(*ZigNode → Target board*) or drop the profile line into your `sdkconfig.defaults`.

## Config layering + build channels

The build config is **layered**, applied in order (later wins):

1. **`sdkconfig.defaults`** — the base for *every* build (flash size, partition table, Zigbee
   role/API, watchdogs, rollback). This is the canonical "what and how" of a build.
2. **`sdkconfig.defaults.<target>`** — IDF auto-applies this (e.g. `.esp32c6` = Wi-Fi + End Device).
3. **`boards/<board>.defaults`** — the board choice + its module toggles.
4. **`variants/<channel>.defaults`** — an optional build channel.
5. **`site.defaults`** — **your deployment**, and it wins over everything above. Gitignored, so
   Wi-Fi credentials cannot be committed by accident. Copy `site.defaults.example` and edit: it
   gathers the settings that describe an installation rather than the firmware — Wi-Fi, mDNS name,
   **timezone**, **pump GPIOs**, display orientation, SD, Zigbee channel. `tools/build_board.sh`
   layers it automatically when the file exists.

   Note that timezone, display orientation and panel autostart can also be changed **at runtime**;
   a runtime change is stored in NVS and **overrides** this file, so a rebuild never silently
   undoes something set on the device.

Channels live in `variants/`:

| Channel | Optimisation | Logging | Rollback | For |
|---|---|---|---|---|
| `release` | size, asserts silent | INFO | on | the shipping image |
| `beta` | size | INFO (runtime-raisable to DEBUG) + run-time stats | on | field testers |
| `debug` | debug | DEBUG | **off** (image stays put to inspect) | the bench |
| `dev` | debug | DEBUG | **off** | a **second node beside your production one** — see below |

```sh
tools/build_board.sh xiao_c6_exp:release     # board + channel
tools/build_board.sh all:beta                # every board, beta channel
tools/build_board.sh xiao_c6_exp:dev         # a dev node that coexists with the real one
tools/build_board.sh xiao_c6                 # no channel = your menuconfig/base settings
```

### Running a dev node next to the real one

Two boards flashed from the same source both advertise **`zignode.local`** and race for the name —
whoever answers first wins, which produces exactly the sort of intermittent confusion you don't want
while debugging. The **`dev`** channel is `debug` plus a distinct identity:

- **mDNS** — `CONFIG_ZIGNODE_MDNS_HOST="zignode-dev"`, so the panel is at **`zignode-dev.local`**.
  The web panel titles itself from that name, so the two panels are visually distinguishable.
- **Zigbee** — no switch needed: Z2M keys devices by **IEEE address**, so a second board joins as its
  own device. Give it a friendly name once (see [zigbee2mqtt/README.md](zigbee2mqtt/README.md)):
  ```sh
  mosquitto_pub -h <broker> -u <user> -P <pass> \
    -t zigbee2mqtt/bridge/request/device/rename \
    -m '{"from":"0x<ieee>","to":"ZigNode dev"}'
  ```
  **Do not** change the `modelId` to distinguish them — the external converter matches on it, and a
  new value would leave the dev board unsupported in Z2M.

Wi-Fi credentials are *not* in git. To bake yours into an isolated build, layer a local file (see
`.gitignore`) onto the defaults chain:

```sh
grep -E '^CONFIG_ZIGNODE_WIFI_(SSID|PASSWORD)=' sdkconfig > sdkconfig.creds.local
idf.py -B build.c6exp.dev -DIDF_TARGET=esp32c6 \
  -DSDKCONFIG="$PWD/build.c6exp.dev/sdkconfig" \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;boards/xiao_c6_exp.defaults;variants/dev.defaults;sdkconfig.creds.local" \
  flash
```

Each `<board>[:<channel>]` builds into its own `build.<board>[.<channel>]/`, so channels never
clobber each other or your working tree.

## Capability matrix

| Board | Chip | modelId | OTA type | Wi-Fi/web | moisture ADC | IR | OLED | buzzer | RTC | SD |
|---|---|---|---|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| `m5nanoh2` | ESP32-H2 | `ZigNode.H2` | `0x1011` | — | ✅ | ✅ | — | — | — | — |
| `xiao_c6` | ESP32-C6 | `ZigNode.C6` | `0x1012` | ✅ | — | — | — | — | — | — |
| `xiao_c6_exp` | ESP32-C6 | `ZigNode.C6Exp` | `0x1013` | ✅ | — | — | ✅ | ✅ | ✅ | ⚠️ off |

A module is compiled+run only when **its Kconfig is enabled AND the board has the hardware**
(`BOARD_HAS_*` in `board_pins.h`). The modelId and OTA image type are distinct per board so
Zigbee2MQTT and the OTA server never confuse two variants on the same chip.

## Pin maps

**M5Stack NanoH2 (ESP32-H2)** — pump G1/G2 = GPIO1/2, IR GPIO3, blue LED GPIO4, button GPIO9,
WS2812 GPIO10/11, moisture ADC on the free Grove pin.

**Seeed XIAO ESP32-C6 (base, both C6 boards)** — pump transistor D9=GPIO20, relay D10=GPIO18,
status LED GPIO15 (active-low), RF switch GPIO3 (power) / GPIO14 (antenna, internal to the module).

**+ Expansion Base** adds, on the XIAO pads (verify against the XIAO-C6 pad map + the Expansion
schematic): I2C SDA D4=GPIO22 / SCL D5=GPIO23 (OLED `0x3C`, PCF8563 `0x51`); buzzer D3=GPIO21;
microSD SPI SCK D8=GPIO19 / MISO D9=GPIO20 / MOSI D10=GPIO18 / CS D2=GPIO2; user button D1=GPIO1
(the XIAO's own GPIO9 button is covered when mounted).

## The SD ↔ pump pin conflict

On the Expansion Base the microSD SPI pins **D9/D10 are the same pads as the pump** (transistor/
relay). So `ZIGNODE_ENABLE_SD` is **off by default**. To use the SD card, relocate the pump to
free pins and enable SD:

```
CONFIG_ZIGNODE_ENABLE_SD=y
CONFIG_ZIGNODE_PIN_TRANSISTOR_GPIO=1     # move the active-HIGH pump pin (e.g. D0=GPIO0/A-pins)
CONFIG_ZIGNODE_PIN_RELAY_GPIO=16         # move the active-LOW pump pin
```

The overrides (`-1` = use the board default) are honoured in `board.c`. Pick free, non-strapping
GPIOs and rewire the pump accordingly.

## Adding a board

1. Add a `config ZIGNODE_BOARD_<NAME>` to the `choice` in `Kconfig` (`depends on IDF_TARGET_*`),
   and a per-board `OTA_IMAGE_TYPE` default.
2. Add a branch to `board_pins.h`: `PIN_*` + the `BOARD_HAS_*` capability macros it wires.
3. Give it a distinct `ZB_MODEL_NAME` in `zigbee_device.c`.
4. Add `boards/<name>.defaults` and the name to `tools/build_board.sh`.

No module or `zignode.c` edit is ever needed — the descriptor (`board.c`, populated from the
`BOARD_HAS_*` macros) and the registry do the rest. For a one-off board you don't want to upstream,
select `CONFIG_ZIGNODE_BOARD_CUSTOM` and put a `board_pins_custom.h` on the include path (plus,
if you like, a weak `zn_board()` override).
