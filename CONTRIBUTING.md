<!-- SPDX-License-Identifier: MIT · Copyright (c) 2026 Ilia Arestov <code@ilia.ae> -->
# Contributing

Thanks for helping improve `zignode`. This is safety-relevant firmware (it drives a pump), so
the bar is "does it stay safe and build for every board", not "does it work on my one board".

## Build & test

```sh
tools/build_board.sh all        # build every board (sequentially — see docs/BOARDS.md)
tools/build_board.sh xiao_c6_exp:debug   # one board + a channel
test/host/run.sh                # host unit tests (no hardware)
```

CI runs the same on every push/PR: a build matrix over the three boards, the host tests, and
advisory lint. Please run them locally first.

## Style & checks

- Install the hooks once: `pipx install pre-commit && pre-commit install`.
- C is 4-space, ~100 cols, functions brace-on-next-line (see `.clang-format`, `.editorconfig`).
  **clang-format is not run in CI and is not a gate.** Measured against the tree it disagrees on
  ~4480 lines — mostly re-wrapping the column-aligned trailing comments this codebase uses to carry
  its explanations — so enforcing it would mean either a reformat that buries real changes or mixed
  styles inside every file. `.clang-format` is there if you want it on new code; match the
  surrounding file first, and **never mass-reformat in a feature PR**.
- `pre-commit` and `eslint` **do** block CI. They check mechanical, objective things
  (whitespace, line endings, YAML/JSON validity, spelling, Python and JS lint), so a failure there
  is a real defect rather than a style opinion.
- The JS converter / tools: `npm run lint`. Python tools: `ruff check`.
- Commits are **GPG-signed**. Keep messages imperative and explain the *why*.

## Adding a module or a board

You should not need to touch `zignode.c`. A module is a new file + a `zn_module_t` descriptor +
one gated line in `src/zn_registry.c` + a Kconfig gate — see **[docs/MODULES.md](docs/MODULES.md)**.
A board is a `board_pins.h` branch + a Kconfig choice entry + a `boards/*.defaults` — see
**[docs/BOARDS.md](docs/BOARDS.md)**. Give a new board a **distinct** Zigbee modelId + OTA image
type.

## Safety rules (non-negotiable)

- The pump is parked OFF before NVS/radio; `zn_pump_control_init()` is the only fatal init.
- Every pump ON goes through `pump_control.c` (max-runtime watchdog, dry-run gate, OTA lock).
- `on_event` handlers must be O(1) / non-blocking; radio calls are no-ops before the stack is up.
- The registry array order (CORE band before RADIO band) is load-bearing — it's host-tested.

## Zigbee2MQTT

Firmware changes that alter the 0xFC00 surface must be mirrored in
`docs/zigbee2mqtt/zignode.js`, and the modelId must match `zigbee_device.c`.

By contributing you agree your work is licensed under the MIT License (see LICENSE).
