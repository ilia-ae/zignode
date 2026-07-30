/*
 * asr.h — what the rest of the firmware can ask about the voice unit (M5Stack Unit ASR, U194).
 *
 * Read-only by design: the unit is an INPUT device, and everything it can make happen it makes
 * happen through the pump's own choke-point (asr.c). Nothing here can start a pump, so a display
 * or a web handler can call it freely.
 *
 * "Present" is a weaker claim than it is for an I2C peripheral, and deliberately so: this unit has
 * no address, no ID register and no handshake — it free-runs and only ever talks when it has
 * recognised something. The only proof it is plugged in is a frame that arrived, so present()
 * stays false until one does (the boot probe, ZIGNODE_ASR_BOOT_PROBE, is what normally supplies
 * that within a second or two of startup).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t     id;      /* last recognised command ID; 0 = nothing heard yet             */
    const char *text;    /* the spoken phrase; NULL for an ID outside M5's built-in table */
    uint32_t    age_s;   /* seconds since it was heard (0 when nothing has been)          */
    uint32_t    count;   /* recognitions since boot                                       */
    uint32_t    stray;   /* bytes discarded while resynchronising — see below             */
} zn_asr_t;

/* How many past recognitions are kept. Four is what fits the display page that reads them, and
 * that is the right sizing rule: this is a "what did it just hear" aid for somebody standing at the
 * device, not an audit trail. The event log already records everything a word actually DID. */
#define ZN_ASR_HIST 4

typedef struct {
    uint8_t     id;
    const char *text;    /* NULL for an ID outside the built-in table */
    uint32_t    age_s;
} zn_asr_hist_t;

/* Recent recognitions, NEWEST FIRST. Returns how many entries were filled (0..min(max, kept)).
 * The boot-probe echo is deliberately absent: it is our own frame coming back, and listing it as
 * something the unit "heard" would make the log lie on the one screen meant to explain the unit. */
int zn_asr_history(zn_asr_hist_t *out, int max);

/* Seconds left in which a pump command will be accepted; 0 when the window is shut, and 0 too when
 * no window is configured (ZIGNODE_ASR_WAKE_WINDOW_S == 0) — in that case commands are always
 * accepted, so use zn_asr_wake_gated() to tell "shut" from "no gate at all" apart. */
uint16_t zn_asr_wake_left_s(void);
bool     zn_asr_wake_gated(void);

/* Re-send the factory command and see whether it comes back. The same test the boot probe runs, on
 * demand: with no address and no ID register there is no other way to ask "are you still there",
 * and a unit that was unplugged an hour ago is otherwise indistinguishable from one that simply has
 * not been spoken to. The unit answers audibly as well, so this is also how you confirm the speaker.
 * Returns false when the port was never opened. */
bool zn_asr_probe(void);

/* Is the unit compiled in AND has it ever spoken to us? */
bool zn_asr_present(void);

/* Latest recognition. Returns false when the port was never opened (module disabled or the UART
 * failed to come up), in which case `out` is untouched.
 *
 * It returns TRUE with .id == 0 for a port that is open and silent — which is the interesting
 * case during bring-up, and why .stray is here: a steadily climbing stray count with a zero id
 * means bytes are arriving and not framing, i.e. a baud or framing-constant problem rather than
 * dead hardware. Those two look identical from the outside otherwise. */
bool zn_asr_read(zn_asr_t *out);
