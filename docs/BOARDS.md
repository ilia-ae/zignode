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

## Why a second I2C bus on D6/D7 does not work (ESP32-C6)

Putting an add-on unit on D6/D7 as its own I2C bus fails with `ESP_ERR_NOT_FOUND`, and no amount of
config fixes it — it is a property of the chip:

```
SOC_I2C_NUM     2      # HP + LP, which reads like "two buses" and is not
SOC_HP_I2C_NUM  1      # <- the actual number of ordinary I2C controllers
```

The one HP controller is already the shared bus (SDA22/SCL23). The second entry is the **LP** I2C
peripheral, which is hard-wired to the LP pads (**GPIO0–GPIO7**) and physically cannot reach
D6 = GPIO16 / D7 = GPIO17.

**Put the unit on the shared bus instead.** I2C is a multi-drop bus — that is the entire point of
it. Five devices sit on it happily here, because their addresses differ:

| addr | device |
|------|--------|
| 0x3c | SSD1306 OLED |
| 0x40 | Unit Scroll (U186) |
| 0x51 | PCF8563 RTC |
| 0x77 | BME688 (Unit ENV Pro, U169) |

Only an **address collision** would be a real conflict, and none of these collide. The Scroll driver
probes both buses at boot (`scroll.c: attach()`), so moving the cable back to D4/D5 is enough — no
rebuild, no config change.

If D6/D7 must carry something, use them as **UART** (`ZIGNODE_PORT2_MODE`), which is what those pins
are natively good for.

## Air quality from the BME688 (Unit ENV Pro, U169)

The BME688 is sold as an IAQ / eCO₂ / VOC sensor and it is one — but **none of those are registers**.
Bosch's own sensor API (vendored under `src/vendor/bme68x/`, BSD-3) returns exactly four quantities:
temperature, pressure, humidity and **gas resistance**. The indices are computed from that
resistance; the marketing describes sensor + software together.

Two ways to get the indices, and this project ships the first:

1. **`src/iaq.c` (default, MIT).** Tracks a clean-air baseline and scores the reading against it on
   a log scale, with a humidity correction. Reports `accuracy` on BSEC's 0–3 scale so a value that
   has not earned trust yet is labelled rather than hidden, and persists the baseline in NVS so a
   reboot does not restart the burn-in. Good for relative changes in a room; not calibrated against
   a reference instrument, and eCO₂ is *inferred from VOC load* — a MOX film cannot detect CO₂.

2. **Bosch BSEC (opt-in, not bundled).** The calibrated implementation. It is a closed pre-compiled
   blob under a clickthrough licence, so it cannot ship inside an MIT repository — you download it
   yourself. There is **no ESP32-C6 archive**, but the **ESP32-C3 one links and runs**: both are
   soft-float RISC-V (`rv32imac` / `rv32imc`, ABI `ilp32`). This is also why BSEC does *not* work on
   the ESP32-P4, which has an FPU and uses `ilp32f`.

## Offline voice control (M5Stack Unit ASR, U194) on D6/D7 as UART

A CI-03T module with its own microphone and speaker. It recognises 42 built-in English words
**entirely on the unit** — no network, no cloud, nothing leaves the device — and pushes one frame per
recognition. There is no handshake and nothing to configure: it starts talking at power-up.

```
CONFIG_ZIGNODE_PORT2_UART=y
CONFIG_ZIGNODE_ENABLE_ASR=y
```

### Wiring: there is no correct orientation, only a matching one

Do not trust the labels — they contradict each other. The unit's pinout table calls the yellow wire
`UART_RX`, named from the *unit's* side, while that same table is headed **PORT.C**, a convention in
which M5Stack names pins from the *core's* side. Whichever one you read, the other says the opposite.

So do not try to derive it. **TX/RX assignment on an ESP32 goes through the GPIO matrix — either pin
can be either role** — which means this is a config value that has to match your cable, not a fact to
look up. Both orientations were tested on hardware and both work once the config agrees:

```
CONFIG_ZIGNODE_PORT2_UART_TX_GPIO=16     # D6 drives the unit
CONFIG_ZIGNODE_PORT2_UART_RX_GPIO=17     # D7 listens
```
…and swapping those two values is the entire fix for a cable plugged the other way round. Do that
before suspecting the hardware.

The reason it needs saying at all is that getting it backwards is **silent**. Both ends are push-pull
CMOS: nothing is damaged, nothing is reported, no bytes arrive — indistinguishable from a dead unit.
That is what `ZIGNODE_ASR_BOOT_PROBE` (on by default) is for. It sends `AA 55 FE 55 AA` at startup,
and because the unit answers both audibly *and* with an echo, the two failures separate cleanly:

| symptom | meaning |
|---------|---------|
| spoken greeting **and** `factory-command echo` in the log | both directions good |
| greeting, no echo | its TX does not reach our RX |
| no greeting at all | our TX does not reach the unit |
| neither, ever | not powered — check it is on **5V**, not 3V3 |

Power must be **5V** (≈250 mA peak while the speaker is driven); the logic is **3V3** straight off the
connector, so no level shifter, and do not back-feed 3V3 into the 5V pin.

### The speaker is loud

The unit announces every recognition. `ZIGNODE_ASR_VOLUME` requests a level at each boot (minimum by
default) — but note that sending a volume id over the wire is **undocumented**: M5 documents exactly
one host→unit command (`0xFE`), so this is best-effort and its failure mode is that nothing changes.
Verify by ear. The reliable route is to **say** `"minimum volume"`, which is one of the 42 built-ins,
and it is printed on the device's own **Say** page for that reason.

It is sent on every boot because whether the unit remembers volume across a power cycle is equally
undocumented.

### Protocol

`AA 55 <id> 55 AA` — 5 bytes, no checksum. M5Stack's own library reads five bytes blindly and drops
mismatches without re-scanning for the preamble, so a single lost byte wedges it; `src/asr.c`
implements a real resynchronising scan instead and accepts the 6-byte variant some firmware emits.

Note this framing is **M5Stack's custom firmware** layered on the CI-03T, not the chip's stock
protocol (which uses a different `A8…8A` scheme). Reflashing the module with a non-M5Stack image
loses it entirely.

### Commands, and what is deliberately missing

Say the wake word (**"Hi, M five"**), then within `ZIGNODE_ASR_WAKE_WINDOW_S`:

| spoken | effect |
|--------|--------|
| turn on / start / open | water for `ZIGNODE_ASR_DOSE_S` |
| one … nine | water for *n* × `ZIGNODE_ASR_NUMBER_STEP_S` |
| turn off / stop / close / pause / zero | stop now (**never gated** — refusing to stop is not a safety feature) |
| ok | log a status line, show the Pump page |

**None of the 42 built-ins is a word for water, pump or plant** — the only appliance nouns in the set
are the lights — so the generic operation words drive the pump. A real "water the plants" command
means regenerating the module's firmware with Chipintelli's Smart Pi tool and reflashing it; a
guessed command ID simply never fires.

### Why voice never latches the pump ON

Speech is the least reliable input this device has, and the link has **no checksum**, so one flipped
bit turns a valid frame into a *different valid frame*. Voice therefore only ever starts a **timed**
run — it never calls the untimed `zn_pump_set(true)` — and that run is still clamped by the pump's
own max-runtime cap, which remains the hard limit. A word misheard across the room waters for the
dose time and stops itself.

The wake window is a second lock on the same door: a corrupted byte pair that happens to frame as
"turn on" cannot reach the pump unless somebody woke the unit first. Repeats of the same id inside
750 ms are suppressed, and a repeated command does **not** re-arm the runtime cap.

## The display, the wheel, and what a press does

Pages are driven by the **Unit Scroll** wheel (one detent = one page); auto-paging is off by default,
because a screen that advances on a timer is a nuisance once there is a wheel. Which pages exist
depends on what is compiled in:

| page | shows | short press does |
|------|-------|------------------|
| Pump | state, live run timer, today's total | 10 s dose, or stop if running |
| Zigbee | link, PAN, parent | — (rejoin needs an API that does not exist yet) |
| Wi-Fi | IP, RSSI, PHY, window left | cycles **window → held open → off** |
| Climate | temperature, humidity, pressure, gas resistance | — |
| Air | IAQ, confidence, eCO₂, bVOC | — (baseline reset needs an API that does not exist yet) |
| Voice | unit state, wake window, counters, **last 3 words heard** | re-run the wiring probe |
| Say | **the phrases this firmware acts on** | — |
| System | heap, CPU, temperature, uptime | — |
| Clock | date, source, drift, zone | ask the coordinator for the time |

Wheel button: **short** = the current page's action, **double** = jump to Pump, **long** = flip the
display 180°. A press that has nothing to do still says so on screen — an unacknowledged press is
indistinguishable from a broken one.

**Voice and Say are two pages on purpose.** They answer different questions and a 21-character line
cannot serve both: *did it hear me* versus *what am I allowed to say*. The second matters more here
than anywhere else in the UI, because a microphone offers no menu — and since none of the unit's 42
words is a word for water or plants, the phrases that work are not the ones anybody would guess.

The **Voice** page separates three states that a boolean would collapse, and the distinction is the
whole diagnosis:

| line | meaning |
|------|---------|
| `unit  listening` | frames are arriving and framing correctly |
| `unit  noise, no frames` | bytes arrive but do not frame — **baud or framing constant**, not wiring |
| `unit  silent` | nothing at all — wiring or power |

Its action re-sends the factory probe, which is the only way to ask this unit "are you still there":
it has no address, no ID register and no handshake, so a unit unplugged an hour ago otherwise looks
identical to one that simply has not been spoken to.

### Wi-Fi: window, held open, off

The wheel cycles three states rather than two, because the two-state version could only offer a
*timed* window — and having the radio drop mid-flash or mid-panel-session is the failure it caused:

```
closed  ->  open for ZIGNODE_WIFI_WINDOW_MAX_MIN   "wifi 15 min"
window  ->  held open, no auto-close               "wifi stays on"
held    ->  closed                                 "wifi off"
```

The panel has the same control (**Keep on** / **Restore window**). A hold is **not persisted**: the
next reboot returns to a timed window, so a forgotten press costs one uptime rather than leaving a
permanently associated station — which is what the window exists to prevent. For a genuinely
always-on deployment set `CONFIG_ZIGNODE_WIFI_ALWAYS_ON`, a decision recorded in the build rather
than in a keypress. The Wi-Fi page names the two apart (`held open` vs `always on`) because they
differ in exactly that way.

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
