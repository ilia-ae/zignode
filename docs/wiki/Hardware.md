# Hardware

## Boards

| board | chip | Zigbee | Wi-Fi | OLED | RTC | SD | add-on ports |
|---|---|---|---|---|---|---|---|
| `m5nanoh2` | ESP32-H2 | ✅ | — | — | — | — | — |
| `xiao_c6` | ESP32-C6 | ✅ | ✅ | — | — | — | — |
| `xiao_c6_exp` | ESP32-C6 | ✅ | ✅ | ✅ | ✅ | ✅¹ | shared I2C + port 2 |

¹ SD is **off by default** — its SPI pins (D9/D10) are the same pads as the pump. Relocate the pump
first if you want it. Full pin maps in `docs/BOARDS.md`.

## The pump

Two output styles, both driven through one choke-point in firmware:

- **`PIN_TRANSISTOR`** — active HIGH
- **`PIN_RELAY`** — active LOW

On a bare test board a relay module on **D0** with no transistor works fine; set the GPIOs in
`site.defaults`. Everything that can start the pump — Zigbee, the web panel, the wheel, voice — goes
through the same call, so it obeys the same interlocks and the same max-runtime cap. **A new input
source must not be able to reach the pump by a path that skips the checks.**

## The shared I2C bus

One bus, many units. The scan at boot prints what answered:

```
I i2c: shared I2C bus: 5 device(s): 0x3c 0x40 0x51 0x6b 0x77
```

| addr | device |
|---|---|
| `0x3c` | SSD1306 OLED (Expansion Base) |
| `0x40` | M5Stack Unit Scroll (U186) — the pager wheel |
| `0x51` | PCF8563 RTC (Expansion Base) |
| `0x77` | BME688 — Unit ENV Pro (U169), see [[Air-Quality]] |

Only an **address collision** is a real conflict. Devices sharing a bus is what a bus is for.

### There is no second I2C bus on the C6

`SOC_HP_I2C_NUM` is **1**, and the shared bus already has it. `SOC_I2C_NUM` is 2 only because it counts
the **LP** controller, which is wired to GPIO0–7 and cannot reach D6/D7. So:

- put add-on I2C units on the **shared bus**, or
- use **port 2 as UART** (which is what D6/D7 are natively good for).

See [[Troubleshooting]] if you hit `ESP_ERR_NOT_FOUND` there.

## Port 2 (D6/D7) — a configurable role

The pins go to a header, and what gets plugged in is a deployment decision, so the role is config:

```
CONFIG_ZIGNODE_PORT2_NONE=y      # nothing
CONFIG_ZIGNODE_PORT2_I2C=y       # not possible on the C6, see above
CONFIG_ZIGNODE_PORT2_UART=y      # a serial peripheral
```

Currently the UART's user is the voice unit — **[[Voice-Control]]**, which also explains why its TX/RX
assignment is a setting rather than a fact.

## Unit Scroll (U186) — the pager

An EC10E encoder, a button and a WS2812C behind an STM32F030 at I2C `0x40`, so it drops onto the shared
bus with no pins of its own.

- **turn** — one detent = one page
- **short press** — the current page's action
- **double press** — jump to Pump
- **long press** — flip the display 180°
- **LED** — mirrors the pump at rest; flashes to acknowledge a press

Auto-paging is **off by default** (`ZIGNODE_OLED_AUTO_PAGE`): once there is a wheel, a screen that
advances on a timer is a nuisance. Direction is invertible (`ZIGNODE_SCROLL_INVERT`) because which way
the unit calls "positive" depends on how it is mounted.

A press that has nothing to do still says so on screen — **an unacknowledged press is
indistinguishable from a broken one.**

## Unit ENV Pro (U169) — climate and air

BME688 at `0x77`. Temperature, humidity, pressure and gas resistance, sampled in forced mode every 30 s
so the heater is off in between. The derived indices and their caveats: **[[Air-Quality]]**.

## Unit ASR (U194) — offline voice

CI-03T with its own mic and speaker, on port 2 as UART. **Needs 5V**, has 3V3 logic.
Everything else: **[[Voice-Control]]**.

## Antenna (XIAO C6)

On-board or external u.FL, switchable at runtime — from the web panel, or `zn_board_set_antenna()`.
The Wi-Fi page shows which is selected.

## Power note

A permanently associated Wi-Fi station alongside a Zigbee router is a configuration Espressif grades as
unstable, which is why Wi-Fi is a **maintenance window** rather than always-on. The wheel can hold it
open for a bench session; that hold is not persisted. See [[Troubleshooting]].
