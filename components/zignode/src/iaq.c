/*
 * iaq.c — see iaq.h. Turns the BME688's raw gas resistance into IAQ / eCO2 / bVOC estimates.
 *
 * THE PHYSICS, because the constants below are otherwise arbitrary-looking. The sensing element is
 * a metal-oxide film held at 320 C. Oxygen adsorbed on its surface traps electrons and keeps the
 * resistance high; reducing gases (VOCs, CO, H2) react with that oxygen and release the electrons,
 * so resistance FALLS as the air gets dirtier. Two consequences shape this file:
 *
 *   1. The response is multiplicative, not linear — a doubling of VOC concentration divides the
 *      resistance by roughly a constant factor. So the gas score is computed on a LOG scale.
 *   2. The absolute resistance of any individual film is meaningless: it varies part-to-part by an
 *      order of magnitude and drifts as the sensor ages. Only the ratio to that same film's own
 *      clean-air value carries information — hence the baseline, which is the real work here.
 *
 * Humidity is folded in because water vapour also donates electrons to the film. Without that term
 * a humid bathroom reads as heavily polluted, which is the classic failure of naive BME680 code.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#include "iaq.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include <math.h>
#include <string.h>

static const char *TAG = "iaq";

#define IAQ_NVS_NS      "plantpump"
#define IAQ_NVS_BASE    "iaq_base"
#define IAQ_NVS_SECS    "iaq_secs"

/* Burn-in: a MOX film that has been unpowered needs time for its surface chemistry to settle, and
 * readings before that are drifting rather than measuring. Bosch quote ~5 min for a usable signal
 * and considerably longer for a trustworthy one; the two thresholds map onto BSEC's accuracy 1/2/3. */
#define BURN_IN_S       300u
#define STABLE_S        1800u

/* Baseline = the clean-air resistance, tracked as an UPPER envelope. Asymmetric on purpose: a
 * rising reading is evidence the air is cleaner than we assumed and should be adopted quickly, but
 * a falling one is ambiguous — it is usually pollution (transient) and only sometimes ageing
 * (permanent). Adapting downwards fast would let the baseline chase a genuinely bad reading and
 * report the room as clean while it is not, which is the failure mode that matters. */
#define TAU_UP_S        300.0f
#define TAU_DOWN_S      43200.0f      /* 12 h */

/* Worst ratio the log scale resolves. Below 5% of baseline everything is simply "very bad". */
#define RATIO_FLOOR     0.05f

#define W_GAS           75.0f         /* weights sum to 100; Bosch's own split is ~ the same */
#define W_HUM           25.0f
#define RH_OPTIMUM      40.0f         /* %RH at which the film is happiest */

/* Flash wear: the baseline is worth preserving but is not precious. Save rarely, and only when it
 * has actually moved — an unconditional save every cycle would be thousands of writes a day. */
#define SAVE_EVERY_S    1800u
#define SAVE_DELTA_PCT  10u

/* How long the last usable gas sample may go unreplaced before these numbers stop claiming to be
 * trustworthy. The indices need a clock of their own because envpro's age_s belongs to the T/RH/P
 * sample, and that one keeps refreshing at full rate while the gas channel is dead: a heater that
 * never stabilises exhausts envpro's retry budget in ~30 s and the module then reports T/RH/P
 * indefinitely, so an IAQ frozen an hour ago would sit behind a "read 0s ago" timestamp. Counted in
 * sampling intervals rather than seconds so the meaning survives a reconfigured interval, and set
 * well past any single-cycle gap — those are the thing zn_iaq_update() deliberately rides out. */
#define STALE_INTERVALS 4u

static float    s_base;             /* clean-air baseline, ohms (float: it is an average)  */
static uint32_t s_valid_s;          /* accumulated seconds of stable-heater operation      */
static uint32_t s_since_save_s;
static float    s_saved_base;
static zn_iaq_t s_out;
static int64_t  s_fresh_us;         /* when the sample behind s_out arrived                */
static uint32_t s_interval_s;       /* nominal spacing, learned from the caller's dt_s     */

void zn_iaq_load(void)
{
    nvs_handle_t h;
    if (nvs_open(IAQ_NVS_NS, NVS_READONLY, &h) != ESP_OK) return;

    uint32_t base = 0, secs = 0;
    if (nvs_get_u32(h, IAQ_NVS_BASE, &base) == ESP_OK && base > 0) {
        s_base       = (float)base;
        s_saved_base = s_base;
        /* Restoring the burn-in clock as well is the point of persisting at all: an OTA reboot
         * should not cost the user another half hour of "unreliable". */
        if (nvs_get_u32(h, IAQ_NVS_SECS, &secs) == ESP_OK) s_valid_s = secs;
        ESP_LOGI(TAG, "baseline restored: %lu ohm, %lu s of history",
                 (unsigned long)base, (unsigned long)s_valid_s);
    }
    nvs_close(h);
}

void zn_iaq_save(void)
{
    if (s_base <= 0.0f) return;
    nvs_handle_t h;
    if (nvs_open(IAQ_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, IAQ_NVS_BASE, (uint32_t)s_base);
    nvs_set_u32(h, IAQ_NVS_SECS, s_valid_s);
    nvs_commit(h);
    nvs_close(h);
    s_saved_base   = s_base;
    s_since_save_s = 0;
}

/* Exponential moving average expressed as a time constant rather than a per-sample weight, so the
 * behaviour does not silently change when the sampling interval is reconfigured. */
static inline float ema(float cur, float target, float tau_s, float dt_s)
{
    const float k = dt_s / (tau_s + dt_s);
    return cur + (target - cur) * k;
}

void zn_iaq_update(uint32_t gas_ohm, uint32_t rh_m1000, bool gas_valid, uint32_t dt_s)
{
    if (dt_s == 0) dt_s = 1;

    /* An unstable heater produces a resistance that reflects the heater, not the air — so the
     * sample is dropped rather than fed to the baseline.
     *
     * What must NOT happen is discarding the previous result along with it. A single unstable
     * cycle is a GAP IN THE DATA, not evidence that the air changed, and clearing `valid` on it
     * blanked the display for a whole sampling interval every time one occurred — including the
     * first measurement after every boot, which is unstable by nature because the heater starts
     * cold. A gap that stops being a gap is caught by the freshness stamp instead, in zn_iaq_get(),
     * which is where a heater that never comes back stops being ridden out. */
    if (!gas_valid || gas_ohm == 0) {
        if (!s_out.valid) s_out.accuracy = ZN_IAQ_UNRELIABLE;
        return;
    }

    const float gas = (float)gas_ohm;

    if (s_base <= 0.0f) s_base = gas;                       /* first sample seeds the baseline */
    else s_base = ema(s_base, gas, gas > s_base ? TAU_UP_S : TAU_DOWN_S, (float)dt_s);

    s_valid_s      += dt_s;
    s_since_save_s += dt_s;
    s_fresh_us      = esp_timer_get_time();
    s_interval_s    = dt_s;

    /* ---- gas term, on a log scale (see the header comment) ---- */
    float ratio = gas / s_base;
    if (ratio > 1.0f)         ratio = 1.0f;
    if (ratio < RATIO_FLOOR)  ratio = RATIO_FLOOR;
    const float gas_score = W_GAS * (1.0f - logf(ratio) / logf(RATIO_FLOOR));

    /* ---- humidity term: a triangle peaking at the optimum ---- */
    const float rh  = (float)rh_m1000 / 1000.0f;
    const float hum_score = (rh < RH_OPTIMUM)
                          ? W_HUM * (rh / RH_OPTIMUM)
                          : W_HUM * ((100.0f - rh) / (100.0f - RH_OPTIMUM));

    float pct = gas_score + (hum_score < 0.0f ? 0.0f : hum_score);
    if (pct < 0.0f)   pct = 0.0f;
    if (pct > 100.0f) pct = 100.0f;

    const float iaq = (100.0f - pct) * 5.0f;                /* BSEC orientation: higher = worse */

    /* ---- eCO2 and bVOC ----------------------------------------------------------------------
     * Neither is measured. A MOX film cannot detect CO2 at all — BSEC infers an EQUIVALENT from
     * VOC load, on the empirical correlation that in an occupied room both rise together with
     * human presence and poor ventilation. The same exponential shape is used here.
     *
     * The anchor is at IAQ 0, not at IAQ 25, and there is no floor. The first version anchored
     * 400 ppm at IAQ 25 and then clamped anything below 400 back up to it — which pinned the value
     * flat for every reading in a clean room, because a clean room sits BELOW 25. It reported a
     * constant 400 for days while the underlying index moved between 15 and 23. A derived number
     * that cannot move is worse than no number: it looks like a working sensor.
     *
     * 420 ppm because that is roughly outdoor air now, and it is the lowest value this can honestly
     * claim — indoor air is never cleaner than what comes in through the window. Doubling every 120
     * IAQ points keeps the familiar bands: ~600 ppm at the top of "good", ~1000 around "lightly
     * polluted", which is where ventilation advice usually starts. */
    const float f = exp2f(iaq / 120.0f);
    float eco2 = 420.0f * f;
    float bvoc = 500.0f * f;                                 /* ppb; ~0.5 ppm in clean air */
    if (eco2 > 40000.0f) eco2 = 40000.0f;                    /* BSEC's own ceiling */
    if (bvoc > 1000000.0f) bvoc = 1000000.0f;

    s_out.iaq      = (uint16_t)(iaq + 0.5f);
    s_out.aq_pct   = (uint8_t)(pct + 0.5f);
    s_out.eco2_ppm = (uint16_t)eco2;
    s_out.bvoc_ppb = (uint32_t)bvoc;
    s_out.base_ohm = (uint32_t)s_base;
    s_out.warmup_s = (s_valid_s >= BURN_IN_S) ? 0 : (uint16_t)(BURN_IN_S - s_valid_s);
    s_out.accuracy = (s_valid_s < BURN_IN_S) ? ZN_IAQ_LOW
                   : (s_valid_s < STABLE_S)  ? ZN_IAQ_MEDIUM
                                             : ZN_IAQ_HIGH;
    s_out.valid    = true;

    ESP_LOGD(TAG, "gas %lu / base %lu ohm -> IAQ %u (%s, acc %d)  eCO2 ~%u ppm  bVOC ~%lu ppb",
             (unsigned long)gas_ohm, (unsigned long)s_base, (unsigned)s_out.iaq,
             s_out.iaq <= 50 ? "excellent" : s_out.iaq <= 100 ? "good"
             : s_out.iaq <= 150 ? "light" : s_out.iaq <= 200 ? "moderate"
             : s_out.iaq <= 300 ? "heavy" : "severe",
             (int)s_out.accuracy, (unsigned)s_out.eco2_ppm, (unsigned long)s_out.bvoc_ppb);

    /* Throttled persistence: time AND a meaningful change, so a perfectly steady room stops
     * writing to flash entirely. */
    if (s_since_save_s >= SAVE_EVERY_S) {
        const float d = fabsf(s_base - s_saved_base);
        if (s_saved_base <= 0.0f || d > s_saved_base * (SAVE_DELTA_PCT / 100.0f)) zn_iaq_save();
        else s_since_save_s = 0;
    }
}

/* Stale indices are aged rather than blanked: the last known air quality is still the most useful
 * thing to put on the screen, and hiding the number the moment a heater misbehaves is the failure
 * mode zn_iaq_update() refuses to reintroduce. What must not survive is the CONFIDENCE — a panel
 * reading "excellent, confidence high" off an hour-old sample is worse than one reading nothing.
 * Downgrading `accuracy` says so through the flag both the panel and the OLED already render, so
 * no caller has to grow a staleness branch to stop lying. */
bool zn_iaq_get(zn_iaq_t *out)
{
    if (!s_out.valid) return false;
    if (!out) return true;
    *out = s_out;

    const int64_t age = (esp_timer_get_time() - s_fresh_us) / 1000000;
    out->age_s = (age > 0xFFFF) ? 0xFFFF : (uint16_t)age;
    if (age > (int64_t)s_interval_s * STALE_INTERVALS) out->accuracy = ZN_IAQ_UNRELIABLE;
    return true;
}
