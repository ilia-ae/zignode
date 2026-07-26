<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 Ilia Arestov -->

# M5NanoH2 Plant Pump — Wiring & External Circuitry

Companion to [`DESIGN.md`](DESIGN.md) §1-2 (the pin map and the control/safety
invariants). This doc is the build sheet: how to wire the two actuator options,
the soil-moisture sensor, and the *external* passives that make the pump
boot-safe. The firmware assumes these passives are present — they are not
optional decoration, they are the primary OFF guarantee during the window before
firmware runs.

Board facts used below come straight from `components/plant_pump/src/private_include/board_pins.h`:

| Silkscreen | GPIO | ADC | Firmware role |
|-----------|------|-----|---------------|
| **G1** (Grove **white**) | GPIO1 | ADC1_CH0 | Transistor gate, **active-HIGH** (HIGH = ON). Moisture ADC in relay mode. |
| **G2** (Grove **yellow**) | GPIO2 | ADC1_CH1 | Relay `IN`, **active-LOW** (LOW = ON). Moisture ADC in transistor mode. |
| **5V / GND** (Grove) | — | — | Module / sensor power + ground. |

> **The whole design pivots on one hard limit: the Grove port gives you exactly
> two user signal pins, G1 and G2.** Everything downstream — one actuator *or*
> two, sensor *or* no sensor — is a consequence of how you spend those two pins.
> See "The two-pin budget" below.

The Grove connector is an **HY2.0-4P**. M5Stack's colour convention: black = GND,
red = 5V, yellow = **G2/GPIO2**, white = **G1/GPIO1**. The 3V3 rail referenced
below (for the relay pull-up and for powering a capacitive sensor) is **not** on
the Grove port — tap it from the board's **3V3 header pad**, not the Grove 5V.

---

## (a) RELAY on G2 — active-LOW — the only option for AC/mains pumps

Opto-isolated relay board. Its `IN` pin sits at the LED side of an optocoupler
pulled up to the module supply; **sinking `IN` to GND lights the opto and
energizes the coil**. So LOW = pump ON, HIGH/released = pump OFF.

```
   CONTROL / SAFE SIDE  (SELV, common GND with the ESP)        ||  MAINS SIDE (LETHAL)
   ---------------------------------------------------- ISO -> ||  -------------------

        +3V3   <- board 3V3 header pad  (NOT the Grove 5V!)
          |
        [ 10k ]  external pull-up -> holds IN HIGH = relay OFF
          |                          during the boot Hi-Z window
          |          +-------------- opto-isolated relay board --------------+
   G2 o---+----------|  IN                                       ||          |
  (GPIO2, yellow)    |                              opto ===> coil||   +------+---o COM
                     |                                            ||   |      |
   3V3 o-------------|  VCC   (opto / logic supply = 3V3)         ||   |  NO o+----> PUMP (AC) live
                     |                                            ||   |      |
   5V  o-------------|  JD-VCC  (coil supply = 5V; REMOVE the     ||   |  NC  |     (unused)
  (Grove)            |           on-board VCC<->JD-VCC jumper)    ||   +------+
   GND o-------------|  GND                                       ||
  (Grove)            +--------------------------------------------+   AC-N o-------> PUMP (AC) neutral
                                                             ISO barrier
```

Notes:
- **External pull-up 10 kΩ, G2 -> 3V3 (mandatory).** During power-on reset the
  pad is Hi-Z (input, floating); a floating active-low `IN` can chatter or latch
  the relay ON. The pull-up guarantees `IN` reads HIGH = de-energized before
  firmware runs. Do **not** rely on the internal pull-up — it is not reliably
  applied through reset/deep-sleep.
- **3V3 drives `IN`, 5V drives the coil.** Use a board with a `JD-VCC` jumper:
  remove it, feed `VCC` (opto/logic reference) from 3V3 and `JD-VCC` (coil) from
  the Grove 5V. Most opto boards trigger fine on a 3.3 V swing because `IN` only
  needs to be pulled to GND. Share signal-side GND with the ESP; keep the coil /
  contact side isolated.
- **Galvanic isolation = this is the AC path.** The optocoupler + the dry relay
  contacts are the only barrier between your SELV wiring and mains. Switch the
  pump's **live** through COM->NO; leave NC unused. Never bring mains onto the
  Grove/ESP side.
- Firmware sets the latch to OFF *before* flipping the pad to output
  (`gpio_set_level(G2,1)` then `gpio_set_direction(..OUTPUT)`), so the pin never
  transiently drives LOW on the way up. Combined with the pull-up, `IN` is HIGH
  the entire time.

---

## (b) TRANSISTOR on G1 — active-HIGH — DC pumps only

Logic-level low-side N-MOSFET, gate on G1. Driving G1 to 3.3 V turns the FET on:
HIGH = pump ON, LOW = pump OFF.

```
            +Vpump   (DC 5 / 12 / 24 V — its OWN supply, NOT the ESP 3V3/5V rail)
               |
      +--------+--------+
      |                 |
   [ PUMP ]           --|<--     flyback diode across the pump (e.g. SS34 Schottky)
   (DC motor,        cathode        BAND / cathode -> +Vpump  (top)
    inductive)       (band) |       plain / anode  -> FET drain (bottom)
      |                     |     reverse-biased while running; clamps the
      +--------+-----------+      inductive turn-off spike (L di/dt)
               |
               | (D) drain
      G1  100R +--+--+
   o--/\/\/----|G    |   N-MOSFET, logic-level: AO3400 / SI2302 / IRLML0030
  (GPIO1 |     | FET |   Rds(on) MUST be spec'd at Vgs = 2.5-3.3 V
  white) |     +--+--+   (IRLZ44N & co. are marginal at 3.3 V — do not use)
       [ 10k ]    | (S) source
         |        |
        GND o-----+------ common ground (ESP GND tied to the pump-supply GND)
```

Notes:
- **Gate series resistor ~100 Ω** (G1 -> gate): limits inrush into the gate
  capacitance and damps ringing.
- **Gate pull-down 10 kΩ, gate -> GND (mandatory).** During reset G1 is
  Hi-Z/floating; the pull-down holds the gate LOW so the FET is OFF at boot. This
  is the boot-safe guarantee for the transistor path. Place it on the **gate**
  side of the 100 Ω (directly gate-to-source), so the gate is held even if G1
  floats.
- **Flyback diode across the pump** (DC motors are inductive): cathode (banded
  end) to +Vpump, anode to the FET drain. It is reverse-biased in normal
  operation and only conducts the kick-back spike when the FET turns off,
  protecting the FET's Vds. For a brushed DC motor, optionally add an RC snubber
  (~100 Ω + 100 nF) across the motor too.
- **True logic-level FET only.** Under-driven gates run hot and can fail *ON* —
  the worst failure mode for an unattended pump.
- **Low-side topology, common ground:** source->GND, drain->pump(-),
  pump(+)->supply(+); tie pump-supply GND to ESP GND.
- **DC only.** Never switch mains with a bare FET — use path (a) for AC.

---

## Boot-safety: why the external resistors are non-negotiable

There is a window between the chip leaving reset and `pump_control_init()`
running (DESIGN §2.1 makes it the *first* hardware call, but it is still not
instantaneous). In that window **the GPIO pads are Hi-Z inputs — floating.** A
floating gate or a floating relay `IN` is undefined; it can drift to a level that
turns the pump ON with nobody watching. The MCU cannot defend against this
because the MCU isn't driving the pin yet.

The external passives defend the pin when firmware can't:

| Path | Passive | What it forces during Hi-Z | Result |
|------|---------|----------------------------|--------|
| Relay (G2) | 10 kΩ **pull-up** to 3V3 | `IN` = HIGH | opto dark -> coil de-energized -> **pump OFF** |
| Transistor (G1) | 10 kΩ **pull-down** to GND | gate = LOW | FET off -> **pump OFF** |

The same passives also cover every *reset* event, not just cold boot: the
Task-Watchdog reset (DESIGN §2.4), a brown-out, or a crash all return the pads to
Hi-Z — and the resistors re-park the pump OFF each time. A firmware hang is
therefore a pump-OFF event by construction. This is why the pull-up must go to
**3V3, not the Grove 5V**, and why you must not omit either resistor "because the
firmware sets the level anyway" — the firmware isn't there yet when it matters.

---

## Soil-moisture sensor — on the free Grove pin

The moisture ADC always reads **the Grove signal pin the active pump mode does
NOT drive** (DESIGN §1):

| Pump mode | Pump pin (driven) | Moisture ADC pin (free) | ADC channel |
|-----------|-------------------|-------------------------|-------------|
| **Relay** (active-LOW) | G2 / GPIO2 | **G1 / GPIO1** | ADC1_CH0 |
| **Transistor** (active-HIGH) | G1 / GPIO1 | **G2 / GPIO2** | ADC1_CH1 |

`moisture_on_mode_change()` re-points the ADC to the newly-free pin on a mode
switch (and disables the sensor with a warning if the switch would collide with
the pump pin). ADC config: one-shot, 12-bit, `ADC_ATTEN_DB_12` (~0–3.1 V full
scale). Two-point field cal (raw in air ≈ 0 %, raw in water ≈ 100 %); a
*capacitive* probe reads higher voltage when dry, so the mapping is inverted.

```
   Grove port                          Capacitive soil sensor
   ----------                          ----------------------
   3V3 header pad o------------------o VCC   <- power from 3V3, NOT Grove 5V (see below)
   free pin (G1 or G2) o-------------o SIG   (AOUT, analog)
   GND (Grove) o--------------------o GND
```

- **Power the sensor from 3V3, not the Grove 5V.** A capacitive sensor's analog
  output tracks its VCC; at 5 V it can swing above the H2 ADC's ~3.1 V range and
  either clip the reading or stress the pad. 3V3 keeps the whole swing inside
  full scale and matches `ADC_ATTEN_DB_12`. Run `SIG` to the free Grove signal
  pin; `SIG` and the pump signal share the single Grove connector, but `VCC`
  comes off the 3V3 header pad.
- Prefer a **capacitive** probe (no electrolytic corrosion). If you must use a
  resistive probe, the firmware/hardware would need to power the probe from a
  spare GPIO and energize it only during the read — out of scope for the
  two-pin Grove wiring here.

---

## The two-pin budget — you cannot have both actuators AND a sensor

The Grove port has exactly two user signals (G1, G2). Every configuration is a
way of spending them:

| You want… | G1 | G2 | Sensor? | `moisture_enabled` |
|-----------|----|----|---------|--------------------|
| Relay pump + moisture (AC pump, auto-water) | moisture ADC | relay `IN` | **yes**, on G1 | `true` |
| Transistor pump + moisture (DC pump, auto-water) | FET gate | moisture ADC | **yes**, on G2 | `true` |
| Both actuators wired, pick mode in software | FET gate | relay `IN` | **no pin left** | **`false`** |

If **both** actuators are physically present (both pins are pump outputs), there
is no analog pin for the sensor: set `moisture_enabled = false` and drive
watering by interval/manual/HA only. And **never hot-swap `mode` at runtime while
a sensor is attached to the pin the new mode will drive** — `pump_set_mode()`
forces both pins OFF and re-arms one driver, which would fight a sensor sharing
that pin; `moisture_on_mode_change()` disables the sensor rather than let them
collide.

---

## Suggested BOM

Buy per the path(s) you actually build; the resistors are cheap enough to keep
both sets on hand.

**Common**
- 1× Grove HY2.0-4P cable / pigtail (to break out G1, G2, 5V, GND)
- 1× capacitive soil-moisture sensor (3V3-tolerant analog out) — *only if using a sensor*
- jumper access to the board's **3V3 header pad** (for the relay pull-up and/or sensor VCC)

**Relay path (a) — AC/mains or isolated DC**
- 1× opto-isolated 1-channel relay module **with a `JD-VCC` jumper**, 5 V coil,
  `IN` triggerable from 3.3 V (e.g. Songle-based board)
- 1× 10 kΩ resistor (G2 -> 3V3 pull-up)
- appropriately-rated mains wiring / enclosure for the AC pump (contacts ≥ pump load)

**Transistor path (b) — DC pumps only**
- 1× logic-level N-MOSFET: **AO3400**, **SI2302**, or **IRLML0030** (SOT-23) —
  or a small pre-made logic-level MOSFET module
- 1× 100 Ω resistor (gate series)
- 1× 10 kΩ resistor (gate -> GND pull-down)
- 1× flyback diode, **SS34** (or similar Schottky, ≥ pump current)
- optional: RC snubber (~100 Ω + 100 nF) for a brushed DC motor
- DC pump + its own supply (5 / 12 / 24 V), sized for the motor stall current

---

### Cross-references
- Pin map & control invariants: [`DESIGN.md`](DESIGN.md) §1-2
- Firmware constants: `components/plant_pump/src/private_include/board_pins.h` (`PUMP_RELAY_PIN`, `PUMP_TRANSISTOR_PIN`,
  `*_OFF_LEVEL`, `MOISTURE_ADC_CH_*`)
- Control/safety rationale (source): research notes, "Water Pump Controller on
  ESP32-H2 — Control, Safety & Local UI Design"
