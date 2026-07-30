# Troubleshooting

Every entry here was found the slow way. They are grouped by **what you observe**, because the
observation is all you have — and the recurring theme is that the most expensive failures in this
project were all *silent*: no error, no log line, nothing red.

## An add-on unit looks dead

### On I2C

Read the boot log first. The bus scan runs once at startup and prints what answered:

```
I i2c: shared I2C bus: 5 device(s): 0x3c 0x40 0x51 0x6b 0x77
```

- **Your unit's address is listed** → the wiring is fine; the problem is in the driver or its config.
- **Nothing answered at all** → power, or SDA/SCL swapped.
- **The scan lists others but not yours** → that unit specifically: power, or an address strap.

This scan costs ~100 ms at boot and exists precisely because a unit on the wrong pins, strapped to the
wrong address, or simply unpowered looks *identical* to one whose driver is broken.

### `ESP_ERR_NOT_FOUND` when opening a second I2C bus

Not fixable in config. **The ESP32-C6 has exactly one ordinary I2C controller**, and the shared bus is
already using it:

```
SOC_I2C_NUM     2     # HP + LP — reads like "two buses" and is not
SOC_HP_I2C_NUM  1     # the actual number
```

The second is the **LP** controller, wired only to GPIO0–7, so it cannot reach D6/D7 either.

**Put the unit on the shared bus.** I2C is multi-drop — that is the whole point. Five devices coexist
there because their addresses differ; only an address *collision* is a real conflict. If D6/D7 must
carry something, use them as UART.

### On UART (the voice unit)

See [[Voice-Control]] — but the short version is that the labels contradict each other, so **swap
`ZIGNODE_PORT2_UART_TX_GPIO` and `..._RX_GPIO` and rebuild** before suspecting the hardware. Both
orientations work; only one matches your cable.

## A new Kconfig option does nothing

The symbol is probably **absent from `sdkconfig` entirely**, which means the code guarded by it
compiled away — with no warning anywhere.

A new option's `default` is consulted *only while a config is being generated*. `SDKCONFIG_DEFAULTS`
seeds `sdkconfig` when it does not exist and never re-applies afterwards. `tools/build_board.sh` now
watches `Kconfig` as well as the defaults layers and regenerates when either moves, so this should not
recur — but if you suspect it:

```sh
grep YOUR_SYMBOL build.<board>/sdkconfig     # absent = never generated
rm build.<board>/sdkconfig && tools/build_board.sh <board>
```

### Related trap: a `bool` that is `n` is not defined at all

So `CONFIG_X ? a : b` **does not compile** when X is off. Test it with `#if`, always.

## Values on screen look wrong

### Air quality reads "excellent" regardless of the air

Look at the **confidence** line. During burn-in (first 5 minutes after a cold start) the baseline is
still being seeded, and the index is pinned near the clean end no matter what the air is doing. That
is why accuracy is displayed rather than hidden — see [[Air-Quality]].

### Temperature between −1 and 0 °C shows as 0

Fixed. If you see it again, it is the integer-division sign-loss bug returning: `-50 / 100 == 0`
discards the minus, so the sign has to be carried separately.

### A reading freezes, then comes back

Expected on the gas sensor: a cycle where the heater is not stable is a **gap in the data**, not a
change in it. The last good value is kept and its age shown, rather than blanking the page for a whole
sampling interval. If the value never updates at all, check `heard`/`stray` style counters — a frozen
number with a rising age is a stalled sensor, a frozen number with a frozen age is a stalled task.

## The web panel is empty / unreachable

### Every table blank, page loads fine

The `<script>` failed to parse — one syntax error kills the whole block, and the page still serves a
perfect HTTP 200 with every button dead. `curl` cannot see this. Run:

```sh
test/host/run.sh          # includes the panel check against repo fixtures
```

That check renders the real page in node against a payload generated from the firmware's own status
format, so it catches a parse error, a renamed element id, and a card that renders nothing.

### Connection refused, or drops mid-task

The Wi-Fi window closed. By design it is a *maintenance window*, not a permanent station. On the
device, the wheel on the **Wi-Fi** page cycles `closed → 15 min → held open → off`; "held open" removes
the auto-close. In the panel: **Keep on**. The hold is deliberately not persisted, so a reboot returns
to a timed window.

## Serial console is silent

If you have just used a tool that drives DTR/RTS, the chip may be sitting in **download mode**. On the
C6's native USB-Serial-JTAG those lines map to IO0/EN and the *order* of intermediate states decides
whether it boots the app or the ROM loader. Recover with:

```sh
python -m esptool --chip esp32c6 -p <port> --after hard_reset flash_id
```

`tools/serial_read.py` is passive by default for this reason; its `--reset` delegates to esptool
rather than driving the lines itself.

Also check the port name — it changes between enumerations (`cu.usbmodem2101` ↔ `cu.usbmodem214401`).
Confirm you have the right board by its MAC before flashing:

```sh
python -m esptool --chip esp32c6 -p <port> chip_id
```

## A test suite is green but proved nothing

Treat this as a bug in the test, not good news. Three real examples from this repo:

| symptom | cause |
|---|---|
| panel check said "skipped" | `\|\| echo skipped` swallowed *every* non-zero exit, including real failures |
| panel check never ran in CI | fixtures were read from `/tmp`, which CI does not have |
| CI lint green with 3112 failures | the linter's exit code was not propagated |

The fix in each case was the same: make the check able to fail, then confirm it *does* by feeding it
something broken.

## Pump-related refusals

The pump refuses rather than explaining itself over Zigbee, so read the flag:

| flag | meaning |
|---|---|
| `INHIBITED` | an update is staged — the device is about to reboot |
| `DRYRUN_BLOCK` | dry-run protection tripped |
| `COOLDOWN` | minimum gap since the last run has not elapsed |

Voice and wheel-initiated runs go through the same choke-point as Zigbee and the web panel, so they
obey the same interlocks and the same max-runtime cap. That is deliberate: a new input source must not
be able to reach the pump by a path that skips the checks.
