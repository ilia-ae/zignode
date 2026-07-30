# Air quality (BME688 / M5Stack Unit ENV Pro, U169)

Temperature, humidity, pressure — and IAQ, eCO₂ and bVOC, which are **not sensor readings**.

```
CONFIG_ZIGNODE_ENABLE_ENVPRO=y
```

## The thing the datasheets and the marketing disagree about

The BME688 is sold as an IAQ / eCO₂ / VOC sensor, and it is one. But **no register holds those
values.** Bosch's own sensor API — vendored verbatim in `src/vendor/bme68x/` — returns exactly four
quantities:

```
temperature   pressure   humidity   gas_resistance
```

Searching that entire 3152-line driver for "IAQ", "VOC" or "eCO2" returns **zero matches**. The
indices are computed *from* gas resistance by Bosch's **BSEC** library, and the product is marketed as
sensor + software together. Both statements are true at once; they are just about different layers.

### Why BSEC is not used here

BSEC is a **closed pre-compiled blob under a clickthrough licence**, so it cannot ship inside an MIT
repository. That is the only blocker — technically it would work:

- there is **no ESP32-C6 archive**, but the **ESP32-C3 one links and runs**: both are soft-float
  RISC-V (`rv32imac` / `rv32imc`, ABI `ilp32`);
- which is also why BSEC does *not* work on the ESP32-P4 — that has an FPU and uses `ilp32f`.

So if you want Bosch-calibrated numbers, download BSEC yourself and use the C3 build. What ships here
is an open implementation instead.

## How the open estimate works

`src/iaq.c`, MIT, ~180 lines. Two physical facts shape all of it:

**The sensing element is a metal-oxide film at 320 °C.** Adsorbed oxygen traps electrons and keeps
resistance high; reducing gases (VOCs, CO, H₂) react with that oxygen and release them, so
**resistance falls as air gets dirtier**.

1. **The response is multiplicative, not linear.** Doubling VOC concentration divides resistance by
   roughly a constant factor — so the gas score is computed on a **log scale**. A linear scale would
   stretch the clean range and squash the dirty one.
2. **Absolute resistance is meaningless.** It varies part-to-part by an order of magnitude and drifts
   with age. Only the ratio to *that same film's* clean-air value carries information — hence the
   baseline, which is where the real work is.

### The baseline

Tracked as an **upper envelope**, asymmetrically:

| direction | time constant | why |
|---|---|---|
| rising | 5 min | evidence the air is cleaner than assumed — adopt it |
| falling | 12 h | ambiguous: usually pollution (transient), sometimes ageing (permanent) |

Adapting downwards quickly would let the baseline chase a genuinely bad reading and report the room as
clean while it is not. **That is the failure mode that matters**, so the asymmetry is heavily biased
against it.

Humidity is folded in (25% weight, optimum ~40% RH) because water vapour also donates electrons to the
film. Omitting that term is the classic naive-BME680 bug: a humid bathroom reads as heavily polluted.

The baseline and burn-in clock are **persisted to NVS**, so an OTA reboot does not cost another half
hour of "unreliable".

## Read the confidence, not just the number

`accuracy` mirrors BSEC's 0–3 scale so the meaning transfers:

| shown | meaning |
|---|---|
| `unreliable` | nothing measured, or the heater is not stable |
| `low` | burn-in — first ~5 min from cold, values still drifting |
| `medium` | baseline established, still moving |
| `high` | baseline stable — worth acting on |

**During burn-in the index is pinned near "excellent" regardless of the actual air.** The film has not
settled and the baseline is only just seeded, so the ratio saturates. This is normal and it is why the
confidence is displayed rather than hidden — an estimate labelled "low" is honest, a bare `42` is not.

On the device the **Air** page shows the number large with its band and confidence; the web panel shows
the same with a gauge and an explicit "these are estimates" note. Neither will show you a figure
without its caveat, which is the point.

## What eCO₂ really is

**A MOX film cannot detect CO₂ at all.** BSEC infers an *equivalent* from VOC load, on the empirical
correlation that in an occupied room both rise together with human presence and poor ventilation. The
same exponential shape is used here — clean air anchored at 400 ppm / 0.5 ppm, doubling every 100 IAQ
points.

Treat eCO₂ and bVOC as **trends, not measurements**. They will tell you a room is getting stuffier.
They will not tell you the ppm, and no amount of arithmetic on a resistance value can.

## Honest summary of what you get

**Good for:** relative changes in one room over time. Cooking, a solvent, a closed room filling up,
ventilation working — all clearly visible.

**Not:** calibrated against a reference instrument, comparable to another BME688 unit's absolute
figures, or a substitute for a real CO₂ (NDIR) sensor.

The gas **resistance** in ohms is also reported raw, on the Climate page and in the API, deliberately
separated from the derived indices so the measured quantity is never mistaken for a computed one.
