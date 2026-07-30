/*
 * iaq.h — air-quality indices derived from the BME688's gas resistance.
 *
 * WHY THIS FILE EXISTS. The BME688 is marketed as an IAQ / eCO2 / bVOC sensor, and it is one — but
 * none of those are registers you can read. The chip measures the RESISTANCE of a heated metal-oxide
 * film, which falls as volatile organics adsorb onto it; the indices are computed from that
 * resistance by Bosch's BSEC library. BSEC is a closed pre-compiled blob under a clickthrough
 * licence, so it cannot ship inside an MIT repository (see docs/BOARDS.md for the opt-in route).
 *
 * So this computes them openly instead. The algorithm is the well-established gas-resistance
 * heuristic: track a clean-air baseline, score the current reading against it, and fold in humidity
 * — since a MOX film's conductivity is humidity-dependent, ignoring RH makes a humid room look
 * polluted.
 *
 * These are ESTIMATES, and the API says so: `accuracy` mirrors BSEC's 0-3 semantics so a caller can
 * refuse to display a number the sensor has not earned yet. They track relative changes in a room
 * well; they are not calibrated against a reference instrument, and eCO2 in particular is inferred
 * from VOC load rather than measured — no MOX sensor can see CO2 at all.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Mirrors BSEC's accuracy scale, so the meaning transfers if BSEC is ever swapped in. */
typedef enum {
    ZN_IAQ_UNRELIABLE = 0,   /* nothing measured yet, heater unstable, or gone stale   */
    ZN_IAQ_LOW        = 1,   /* burn-in: the film is still settling, values drift      */
    ZN_IAQ_MEDIUM     = 2,   /* baseline established but still moving                  */
    ZN_IAQ_HIGH       = 3,   /* baseline stable — the number is worth acting on        */
} zn_iaq_accuracy_t;

typedef struct {
    uint16_t          iaq;          /* 0..500, BSEC convention: HIGHER = WORSE air     */
    uint8_t           aq_pct;       /* 0..100, inverse of the above — nicer on a gauge */
    zn_iaq_accuracy_t accuracy;     /* how much to trust `iaq`                          */
    uint16_t          eco2_ppm;     /* CO2 EQUIVALENT, inferred from VOC load           */
    uint32_t          bvoc_ppb;     /* breath-VOC equivalent, parts per billion         */
    uint32_t          base_ohm;     /* current clean-air baseline resistance            */
    uint16_t          warmup_s;     /* seconds of burn-in still remaining (0 = done)    */
    uint16_t          age_s;        /* seconds since the sample behind these numbers    */
    bool              valid;        /* false = there is nothing to show yet             */
} zn_iaq_t;

/* Feed one sensor sample. `dt_s` is the nominal sampling interval, which is what makes the baseline
 * adapt at a wall-clock rate rather than a per-sample one. A sample with gas_valid=false (heater not
 * yet stable) is dropped whole: it moves neither the baseline nor the accuracy clock, so a heater
 * that never settles leaves `accuracy` where it was instead of ageing into a trust it has not
 * earned. Caller-side reasoning for passing the nominal interval is in envpro.c's collect(). */
void zn_iaq_update(uint32_t gas_ohm, uint32_t rh_m1000, bool gas_valid, uint32_t dt_s);

/* Latest indices. Returns false only when nothing has ever been computed; `out` is then untouched.
 * A result whose feeding sample has gone stale is still returned — blanking the air page over a gap
 * the estimator is built to ride out is the worse failure — but it arrives with `age_s` set and
 * `accuracy` forced to UNRELIABLE, so no caller presents an hour-old number as earned. */
bool zn_iaq_get(zn_iaq_t *out);

/* Persist / restore the baseline across reboots. Without this every power cycle restarts the
 * burn-in, and a device that reboots for an OTA would spend its first half hour reporting numbers
 * it has flagged as unreliable. */
void zn_iaq_load(void);
void zn_iaq_save(void);
