<!-- SPDX-License-Identifier: MIT · Copyright (c) 2026 Ilia Arestov <code@ilia.ae> -->
# Security Policy

## Reporting a vulnerability

Email **code@ilia.ae** (subject `plant_pump security`). Please do **not** open a public issue for a
vulnerability. Include the board, firmware version, and how to reproduce. You'll get an
acknowledgement; fixes for confirmed issues ship in a patch release with credit if you want it.

## Threat model & what the firmware already does

This is a DIY, LAN-local Zigbee/Wi-Fi pump controller — not an internet-exposed device. The
safety-critical property is **the pump cannot run away or run dry**, and that is defended in
firmware regardless of the security posture:

- Pump parked OFF before radios; every ON bounded by a hard max-runtime watchdog + fail-safe drive.
- Dry-run gate, min-off cooldown, and an OTA maintenance lock (no update while pumping).
- OTA images are health-gated with bootloader **rollback** (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`).
- The Wi-Fi/web panel is a self-closing maintenance window by default; its auth is optional.

## Secure Boot & Flash Encryption — intentionally OFF (documented)

Secure Boot v2 and Flash Encryption are **not enabled** by default, on purpose:

- They burn **irreversible eFuses** — a mistake bricks the board permanently.
- They break the project's easy **USB reflash** and complicate the **OTA + rollback** flow that is
  the actual safety mechanism here.
- For a DIY pump on a home LAN the threat they address (an attacker with physical flash access
  cloning/altering the image) is low, and the cost/risk is high.

If a deployment needs them (e.g. a commercial build), enable per the ESP-IDF guides and test OTA +
rollback end-to-end first:

```
CONFIG_SECURE_BOOT=y
CONFIG_SECURE_BOOT_V2_ENABLED=y
CONFIG_SECURE_FLASH_ENC_ENABLED=y
```

Mind that signed OTA images and a matching signing key become mandatory, and rollback interacts
with the anti-rollback secure-version counter.

## Provenance

Releases are GPG-signed git tags; `LICENSE`/`COPYRIGHT`/`CITATION.cff` carry OpenTimestamps proofs.
