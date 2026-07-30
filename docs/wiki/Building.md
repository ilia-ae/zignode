# Building and flashing

ESP-IDF **v5.4.4**. Three boards, and the board is chosen independently of the chip.

```sh
source ~/esp/esp-idf/export.sh
tools/build_board.sh xiao_c6_exp          # one board
tools/build_board.sh xiao_c6_exp:dev      # ...with the dev channel
tools/build_board.sh all                  # all three, sequentially
```

Each board builds into its **own** `build.<board>[.<variant>]/` with its own `sdkconfig`. Never run
`idf.py set-target` in the working tree — it rewrites the shared config and wipes credentials.

| board | chip | what it is |
|---|---|---|
| `m5nanoh2` | ESP32-H2 | M5Stack NanoH2, Zigbee only |
| `xiao_c6` | ESP32-C6 | Seeed XIAO C6, bare — Zigbee + Wi-Fi |
| `xiao_c6_exp` | ESP32-C6 | XIAO C6 on the Expansion Base — OLED, RTC, SD, add-on units |

## Config is layered

Later layers win:

```
sdkconfig.defaults              base, committed
  boards/<board>.defaults       per-board pins and capabilities, committed
    variants/<channel>.defaults dev / prod, committed
      site.defaults             YOUR machine — gitignored
```

`site.defaults` is where Wi-Fi credentials, your pump GPIOs, timezone, and which add-on units you have
actually plugged in belong. It is gitignored on purpose: **never commit it.**

### Two traps that cost real time

**`SDKCONFIG_DEFAULTS` only seeds a config that does not exist yet.** Afterwards the generated
`sdkconfig` is treated as yours and defaults are never re-applied — so an edited layer looks silently
ignored. `build_board.sh` compares mtimes and regenerates when any layer *or `Kconfig` itself* is newer.

**A `bool` that is `n` is not defined at all**, so `CONFIG_X ? a : b` does not compile when X is off.
Use `#if`. This bites every time.

## Flashing

Confirm you have the right board first — **the port name changes between enumerations**:

```sh
python -m esptool --chip esp32c6 -p /dev/cu.usbmodem214401 chip_id      # check the MAC
```

Then the app partition alone is enough for a code change:

```sh
python -m esptool --chip esp32c6 -p <port> -b 460800 \
  --before default_reset --after hard_reset write_flash \
  --flash_mode dio --flash_size 4MB --flash_freq 80m \
  0x20000 build.xiao_c6_exp.dev/zignode.bin
```

The full command including bootloader and partition table is printed at the end of every build.

## Reading the log

```sh
~/.espressif/python_env/idf5.4_py*/bin/python tools/serial_read.py <port> 45
~/.espressif/python_env/idf5.4_py*/bin/python tools/serial_read.py <port> 45 --reset
```

Passive by default — it holds DTR high and never pulses RTS, because on the C6's native
USB-Serial-JTAG those lines map to IO0/EN and the wrong sequence strands the chip in **download mode**,
silent. `--reset` is opt-in and delegates to esptool, which owns the per-chip variants of that dance.

## Tests

```sh
test/host/run.sh          # no hardware, no ESP-IDF needed
```

Three suites: RTC date arithmetic, module-registry ordering (pump safety depends on CORE preceding
RADIO), and the **web panel rendered in node** against fixtures in `test/host/fixtures/`.

That last one exists because `curl` cannot catch the failure that actually happened: a syntax error in
the panel's `<script>` served a perfect HTTP 200 with every table empty and every button dead. The
fixtures are committed — and `status.json` is **generated from `web_ui.c`'s own format string**, so it
cannot fall behind what the firmware emits.

If you add a field to the status JSON, regenerate the fixture rather than hand-editing it.

## Where things live

| | |
|---|---|
| `components/zignode/src/` | modules — one peripheral or concern per file |
| `components/zignode/src/private_include/` | internal headers |
| `components/zignode/src/vendor/` | third-party, verbatim (Bosch BME68x, BSD-3) |
| `components/zignode/src/web/index.html` | the panel — gzipped into the binary at build time |
| `docs/zigbee2mqtt/` | the external converter |
| `boards/`, `variants/` | config layers |
