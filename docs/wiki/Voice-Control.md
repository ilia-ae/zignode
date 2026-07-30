# Voice control (M5Stack Unit ASR, U194)

Offline speech recognition on a CI-03T module with its own microphone, echo cancellation and speaker.
It recognises **42 fixed English words entirely on the unit** — no network, no cloud, nothing leaves
the device — and pushes one 5-byte frame per recognition. There is no handshake and nothing to
configure: it talks from power-up.

```
CONFIG_ZIGNODE_PORT2_UART=y
CONFIG_ZIGNODE_ENABLE_ASR=y
```

## Wiring: there is no correct orientation, only a matching one

**Do not derive this from the labels — they contradict each other.** The unit's pinout table calls the
yellow wire `UART_RX`, named from the *unit's* side, while that same table is headed **PORT.C**, a
convention in which M5Stack names pins from the *core's* side. Whichever you read, the other says the
opposite.

Which is why this is a **setting, not a fact**: TX/RX go through the ESP32's GPIO matrix, so either pin
can be either role. Both orientations were tested on hardware and both work once the config agrees:

```
CONFIG_ZIGNODE_PORT2_UART_TX_GPIO=16     # D6 drives the unit  → yellow
CONFIG_ZIGNODE_PORT2_UART_RX_GPIO=17     # D7 listens          → white
```

**If it is silent, swap those two values and rebuild.** That is the entire fix for a cable plugged the
other way round, and it is cheaper than doubting the hardware.

- **5V power** (≈250 mA peak while the speaker is driven) — it will not run on 3V3.
- **3V3 logic** straight off the connector — no level shifter, and never back-feed 3V3 into the 5V pin.

### The boot probe tells you *which* wire is wrong

Getting the orientation backwards is **silent**: both ends are push-pull CMOS, so nothing is damaged,
nothing is reported, no bytes arrive — indistinguishable from a dead unit. `ZIGNODE_ASR_BOOT_PROBE`
(on by default) sends `AA 55 FE 55 AA` at startup, and because the unit answers *both audibly and with
an echo*, the failures separate cleanly:

| what you observe | what it means |
|---|---|
| spoken greeting **and** `factory-command echo` in the log | both directions good |
| greeting, no echo | its TX does not reach our RX |
| no greeting at all | our TX does not reach the unit |
| neither, ever | not powered — check it is on 5V |

Working, on the log:

```
I asr: Unit ASR on port 2: TX GPIO16 -> yellow, RX GPIO17 <- white, 115200 8N1
I asr: aa 55 fe 55 aa
I asr: factory-command echo — TX and RX both reach the unit
```

## What to say

Say the wake word, then the command inside the window:

| spoken | effect |
|---|---|
| **"hi, M five"** | wake — the unit answers, opening the command window |
| "turn on" / "start" / "open" | water for `ZIGNODE_ASR_DOSE_S` (10 s default) |
| "one" … "nine" | water for *n* × `ZIGNODE_ASR_NUMBER_STEP_S` (5 s default) |
| "turn off" / "stop" / "close" / "pause" / "zero" | stop now — **never gated** |
| "ok" | log a status line, jump to the Pump page |
| "minimum volume" | quiet its speaker |

The device carries this list on its own **Say** page, which matters more than it sounds: every other
input advertises its options — the wheel has pages, the panel has buttons — but **a microphone offers
no menu**, and a phrase that is not in the table is indistinguishable from a unit that is not
listening.

### There is no word for "water"

None of the 42 built-ins is a word for water, pump, plant or fan; the only appliance nouns are the
lights. So the generic operation words drive the pump. A real *"water the plants"* means regenerating
the module's firmware with Chipintelli's Smart Pi tool and reflashing the unit — a **guessed command ID
will simply never fire**, so do not add one speculatively.

## Why voice can never latch the pump on

Speech is the least reliable input this device has, and the link **has no checksum** — so one flipped
bit turns a valid frame into a *different valid frame*. A television, a conversation, or a misheard
syllable is a realistic trigger.

Three independent limits, and they are layered on purpose:

1. **Timed runs only.** Voice never calls the untimed "on"; it can only start a run that stops itself.
2. **The pump's own max-runtime cap** still clamps it, and a repeated word does **not** re-arm that cap
   — otherwise a phrase on a loop could water indefinitely while every individual request looked legal.
3. **The wake window** (`ZIGNODE_ASR_WAKE_WINDOW_S`, 15 s) gates starts. With no checksum on the link, a
   corrupted byte pair that happens to frame as "turn on" still cannot reach the pump unless somebody
   woke the unit first.

Stops are never gated. **Refusing to stop is not a safety feature.**

## The speaker is loud

`ZIGNODE_ASR_VOLUME` requests a level at every boot (minimum by default). Be aware this is
**best-effort**: M5 documents exactly one host→unit command (`0xFE`), so sending a volume id over the
wire is undocumented, there is no acknowledgement and no register to read back. The log says
*requested*, not *set* — **verify by ear**. The reliable route is to say `"minimum volume"`.

It is re-sent on every boot because whether the unit persists volume across a power cycle is equally
undocumented.

## The Voice page

Its state line separates three cases that a boolean would collapse, and the distinction *is* the
diagnosis:

| line | meaning |
|---|---|
| `unit  listening` | frames arriving and framing correctly |
| `unit  noise, no frames` | bytes arrive but do not frame — **baud or framing constant**, not wiring |
| `unit  silent` | nothing at all — wiring or power |

Below that: the wake window countdown, recognition and stray-byte counters, and **the last three words
heard** with their ages. The log records a word *before* acting on it, so "I said it and nothing
happened" is answerable — a log of only the words that worked could not answer it.

**Short press re-runs the wiring probe.** Worth a button because this is the one peripheral that cannot
be polled: no address, no ID register, no handshake. Until it recognises something there is no way to
tell "plugged in and waiting" from "unplugged an hour ago" except by making it answer. It replies out
loud too, so this doubles as a speaker check.

## Protocol

```
AA 55 <id> 55 AA              recognition — the id is the only variable byte
AA 55 <id> <payload> 55 AA    a 6-byte variant M5's own parser also accepts
```

No checksum, no length field. Framing was verified three ways before a line was written: M5's parser,
its transmitter, and the `AA 55 <ID> 55 AA` printed in the command PDF.

`src/asr.c` implements a **resynchronising scan** rather than M5's approach of reading five bytes
blindly and dropping mismatches — that wedges permanently on a single lost byte. Stray bytes dropped
while resyncing are counted and surfaced, because a rising stray count with no recognitions is a
framing/baud fault and looks nothing like dead hardware once you can see the number.

Note this framing is **M5Stack's firmware** layered on the CI-03T, not the chip's stock protocol
(which uses a different `A8…8A` scheme). Reflashing the module with a non-M5Stack image loses it.

### Bring-up aid

`CONFIG_ZIGNODE_ASR_HEXDUMP=y` logs **every received byte at INFO, before any framing is applied** —
for the first power-up of a unit, where the question is "is it saying anything at all" and a wrong
framing constant looks exactly like a dead unit. Noisy; leave it off in normal use.
