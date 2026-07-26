<!--
SPDX-License-Identifier: MIT
Copyright (c) 2026 Ilia Arestov
-->

# M5NanoH2 Plant Pump — Zigbee OTA

Firmware updates ship over **Zigbee OTA** (ZCL OTA Upgrade cluster), not USB.
The device is an OTA **client** on EP10; a coordinator/OTA server (Zigbee2MQTT,
ZHA, or the SDK `ota_server` example) hosts the image and pushes it. Two flash
slots (`ota_0` / `ota_1`) let a bad image roll back.

Requires `CONFIG_PLANT_PUMP_ENABLE_OTA=y` (default). The OTA client cluster is added in
`zigbee_device.c::create_ota_cluster()`.

---

## 1. Dual-slot partition layout

From `partitions.csv` — two equal 1.5 MB app slots plus the Zigbee NVS:

```
ota_0    app  ota_0  0x180000   # slot A (1.5 MB)
ota_1    app  ota_1  0x180000   # slot B (1.5 MB)
otadata  data ota    0x2000     # which slot boots
```

The running app writes the incoming image into "the other" slot
(`esp_ota_get_next_update_partition()`), then flips `otadata` to it on finish.
`sdkconfig.defaults` sets `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, so a slot that
never confirms itself healthy is reverted by the bootloader (see §4).

---

## 2. OTA identity (must match, exactly)

These fields form the OTA image header and decide **which device an image is offered
to**. They come from Kconfig so the header can be generated from the build instead of
typed in twice:

| Field | Value | Where |
|---|---|---|
| Manufacturer code | `0x131B` | `OTA_UPGRADE_MANUFACTURER` (== `PUMP_MANUF_CODE`) |
| Image type — **ESP32-H2** | `0x1011` | `CONFIG_PLANT_PUMP_OTA_IMAGE_TYPE` |
| Image type — **ESP32-C6** | `0x1012` | `CONFIG_PLANT_PUMP_OTA_IMAGE_TYPE` |
| File version (current) | `0x01010101` | `CONFIG_PLANT_PUMP_OTA_FILE_VERSION` |
| HW version | `0x0101` | `OTA_UPGRADE_HW_VERSION` |
| Max data size / chunk | `223` | `OTA_UPGRADE_MAX_DATA_SIZE` |

> ### The image type MUST differ per board
> A coordinator matches an image on **manufacturer code + image type only** (verified in
> `zigbee-herdsman`'s `findMatchingOtaImage`; `modelId` is an *optional* extra filter).
> Give the H2 and the C6 the same image type and Zigbee2MQTT will happily push an
> ESP32-C6 image to an ESP32-H2 — a different chip, so the bootloader rejects it and the
> board sits on the rollback path. Add a new value in `CONFIG_PLANT_PUMP_OTA_IMAGE_TYPE`
> for every new board, and set `modelId` in the index as a second line of defence.

**The new image's file version MUST be strictly greater than the version the device is
currently running**, or the update is never offered. Treat `PLANT_PUMP_OTA_FILE_VERSION`
as an opaque counter and add one per release — v1.0.0 shipped a hard-coded `0x01010100`,
so v1.1.0 is `0x01010101`. The human-readable version lives in the Basic cluster's
`swBuildId` (what Home Assistant shows) and is set by `ZB_SW_BUILD_ID`.

> The Basic-cluster identity strings are `manufacturerName = "ilia-ae"` and
> `modelID = "M5NanoH2.PlantPump"` / `"PlantPump.C6"` (`ZB_MANUF_NAME` / per-board
> `ZB_MODEL_NAME`). Keep the Z2M converter's `zigbeeModel`/`vendor` in sync with these.

---

## 3. Produce the `.ota` file

A coordinator will not touch a raw `.bin`: it parses the file and asserts the OTA Upgrade
File Identifier `0x0BEEF11E`, then reads the manufacturer code, image type and file
version out of that header. `tools/make_ota.py` writes exactly that container.

```bash
idf.py set-target esp32c6 && idf.py build       # or esp32h2
tools/make_ota.py --build-dir build --out dist/plant-pump-c6-1.1.0.ota
```

Everything comes out of **one build directory** — the binary from
`project_description.json`, the OTA identity from `config/sdkconfig.json` — both written
by the build that produced that binary. That is deliberate: reading the top-level
`sdkconfig` instead would let a stale file describe a binary it did not build, and an
`.ota` whose header disagrees with the running firmware is either never offered or
offered forever.

It prints what it wrote, including the `sha512` you can paste into the index:

```
dist/plant-pump-c6-1.1.0.ota
  target        esp32c6
  manufacturer  0x131b
  image type    0x1012
  file version  0x01010101  (16843009)
  payload       617296 bytes
  total         617358 bytes
  sha512        18517d3a…
```

> The SDK's own `image_builder_tool.py` does the same job, but it lives in the
> `esp-zigbee-sdk` repo — **not** in the managed component under
> `managed_components/espressif__esp-zigbee-lib*/` — so using it means cloning a second
> repo and re-typing the identity fields by hand. `tools/make_ota.py` needs neither.

---

## 4. Anti-brick: the health gate and the pump interlock

`sdkconfig.defaults` sets `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, so an OTA-installed
image boots in `ESP_OTA_IMG_PENDING_VERIFY` and the bootloader **reverts to the previous
slot on the next reset unless the image confirms itself**.

> A serial flash is not affected: `ota_data_initial.bin` leaves the state `UNDEFINED`,
> not `PENDING_VERIFY`, so `idf.py flash` can never put you on the rollback path. Only
> OTA-installed images can, and their fallback is the image they replaced.

**`components/plant_pump/src/ota_guard.c` owns the confirmation.** It deliberately does
*not* call `esp_ota_mark_app_valid_cancel_rollback()` at the end of init — reaching the
end of init proves almost nothing, since a broken image gets there too. It polls every
5 s and confirms only when:

| Condition | Kconfig | Why |
|---|---|---|
| The pump is parked | — (no fallback, ever) | An image whose first act is to latch the pump on is precisely what rollback is for |
| Zigbee has joined | `PLANT_PUMP_OTA_CONFIRM_DELAY_S` (60 s) | If the image cannot be reached, it cannot be fixed |
| …or the fallback elapsed | `PLANT_PUMP_OTA_CONFIRM_FALLBACK_S` (600 s) | A coordinator that is simply switched off is not the image's fault |

Either outcome lands in the event log (`OTA` / `PP_OTA_EVT_CONFIRMED` or
`…_UNCONFIRMED`), so you can tell afterwards *why* an image was kept.

### Testing the gate without sitting through a transfer

A real Zigbee download of this firmware measured **16–100 B/s** (see §5), i.e. hours. That is
far too slow to iterate on the thing that actually protects you. `tools/stage_pending_verify.py`
puts the flash into exactly the state a finished OTA leaves behind — image in the other slot,
otadata pointing at it with `ota_state = NEW` — in about ten seconds. Nothing under test is
skipped: the bootloader's `NEW → PENDING_VERIFY` promotion, the gate and the rollback all run
unchanged; only the byte transport differs.

```bash
tools/stage_pending_verify.py --port /dev/cu.usbmodem101 --build-dir build_next --slot 1
# then reset once and watch the serial log
```

Two things it has to get right, both learned the hard way:

- `otatool.py switch_ota_partition` is **not** enough: it rewrites `ota_seq` and its CRC and
  leaves `ota_state` untouched, so the slot boots as `UNDEFINED`, rollback is never armed and
  the test passes while proving nothing.
- every `esptool write_flash` hard-resets the chip when it finishes, and that reset **consumes
  the one PENDING_VERIFY boot you meant to watch** — the device boots the staged image before
  a monitor can attach, and the next reset then rolls it back. The tool writes with
  `--after no_reset` so the caller owns the single meaningful boot.

Both paths verified on hardware (XIAO ESP32-C6):

```
# confirm path
I (176) boot: Loaded app from partition at offset 0x1a0000
W (313) ota_guard: running ota_1 in PENDING_VERIFY — the gate decides whether it stays
I (319) zb: rejoined existing network (PAN 0x1a62)
I (5313..55313) ota_guard: pending verify: Ns up, joined=1
W (60335) ota_guard: image confirmed (healthy and joined) — rollback cancelled
-> otadata: seq=2  state=VALID  -> boots ota_1

# rollback path: reset before the gate confirms
I (30) boot: No factory image, trying OTA 0
I (156) boot: Loaded app from partition at offset 0x20000
-> otadata: seq=2  state=ABORTED   (written by the bootloader, not by us)
```

The rollback log line reads oddly — "No factory image, trying OTA 0" is the *invalid otadata*
branch — because the bootloader first marks the unconfirmed entry `ABORTED`, which leaves no
valid entry at all, and then falls back to slot 0. That is the mechanism working, not a fault.

### The pump interlock

The update lands via a reboot, and a reset leaves the relay's **active-LOW** control line
floating rather than driven off — so a reboot with the pump running can keep water
flowing. `on_ota_value()` therefore:

- **refuses the download outright if the pump is running** (`PP_OTA_EVT_REFUSED`); the
  coordinator can offer the image again a moment later. Interrupting a watering cycle is
  the lesser evil compared with rebooting mid-pulse, but declining is better than both.
- takes a **maintenance lock** for the whole download (`pp_pump_inhibit()`), which refuses
  every start — manual and button presses included — and shows up as
  `PUMP_FLAG_INHIBITED` in `status_flags`.
- parks the pump OFF explicitly before `esp_restart()`, belt and braces.
- releases the lock on abort/error, **and** on a stall timeout
  (`PLANT_PUMP_OTA_STALL_TIMEOUT_S`, 300 s) — a coordinator that vanishes mid-transfer
  never sends an abort, and a plant locked out until someone notices is not acceptable.

The transfer itself: `esp_ota_begin` on `START` → `esp_ota_write` per `RECEIVE` chunk → on
`FINISH` `esp_ota_end` (validates the image), `esp_ota_set_boot_partition`, `esp_restart`.
Any failure along the way releases the lock and keeps the image already running.

---

## 5. Pushing the image from a coordinator

### Zigbee2MQTT

Nothing is published anywhere: Z2M reads the image off its own disk.

1. Copy the `.ota` into the Z2M **data dir** (`/config/zigbee2mqtt/` on Home Assistant OS):
   ```
   /config/zigbee2mqtt/ota/plant-pump-c6-1.1.0.ota
   /config/zigbee2mqtt/ota-index.json      <- docs/zigbee2mqtt/ota-index.json
   ```
2. Point Z2M at the index in `configuration.yaml`:
   ```yaml
   ota:
     zigbee_ota_override_index_location: ota-index.json
   ```
   Then restart Z2M. Facts verified against the installed zigbee2mqtt 2.12 /
   zigbee-herdsman rather than the docs:
   - A **relative** path — for the index *and* for each entry's `url` — resolves against
     the Z2M data dir. Absolute paths and `http(s)://` URLs are used as-is.
   - The index is a **JSON array**. For a local file you may omit `manufacturerCode`,
     `imageType` and `fileVersion`: herdsman parses them out of the `.ota` header itself.
     One less place for the numbers to disagree.
   - `modelId` is matched against the device's **Basic-cluster model id**
     (`M5NanoH2.PlantPump` / `PlantPump.C6`), *not* the Z2M `model` name.
   - `manufacturerName` is an **array** (`["ilia-ae"]`) — it is matched with `.includes()`.
   - The override index is prepended to the public one, so your entries win.

   `docs/zigbee2mqtt/ota-index.json` is ready to copy:
   ```json
   [
     {"url": "ota/plant-pump-h2-1.1.0.ota", "modelId": "M5NanoH2.PlantPump",
      "manufacturerName": ["ilia-ae"]},
     {"url": "ota/plant-pump-c6-1.1.0.ota", "modelId": "PlantPump.C6",
      "manufacturerName": ["ilia-ae"]}
   ]
   ```
3. The converter marks both boards OTA-capable with `ota: true` on the definition (Z2M
   derives `supports_ota` from it), so the device gets an **Update** entity.

### Press *Update*, not *Check* — and what happens if you do

Measured on a live network, not read from a manual:

- **"Check for new update" always answers the device with `NO_IMAGE_AVAILABLE`** — by
  design, so that a check cannot start a download. Z2M still reports "OTA update
  available", so the check is honest about the *result*; it just refuses to act.
- After that reply the ZCL client **stops answering Image Notify until its query interval
  elapses**. With the ZCL default of 24 h, one check made the Update button fail with
  *"Device didn't respond to OTA request"* for a whole day. Hence
  `CONFIG_PLANT_PUMP_OTA_QUERY_INTERVAL_MIN` (60 min): the device asks again on its own,
  so an image sitting in the index gets picked up unattended within the hour.
- If the pump was running and the firmware **refused** the download, Z2M keeps the device
  marked busy until its own transfer timeout, and an immediate retry is rejected with
  *"OTA update or check for update already in progress"*. Wait a couple of minutes, or
  just leave it — the next scheduled query will pick the image up.
### A transfer is slow — and Z2M's estimate is worse than reality

Measured on a 75-device network, 617 KB image, device at LQI ~110:

| | |
|---|---|
| Blocks actually delivered | **28 per minute** (223 B each) → **~104 B/s** |
| Real time for 617 KB | **~100 minutes** |
| Z2M's own "remaining" | 7–8 hours — it extrapolates from the first, slowest seconds; ignore it |
| Device-side rate limiting | none — the client sends `minimumBlockPeriod: 0` |

So the pacing is the coordinator's: Z2M's `ota.image_block_response_delay` defaults to
**250 ms**. Lowering it is the knob if 100 minutes is too long:

```yaml
ota:
  zigbee_ota_override_index_location: ota-index.json
  image_block_response_delay: 50      # default 250; lower = faster, more channel pressure
```

Do not raise `default_maximum_data_size` (50) hoping for more — it only applies when the
device does not state its own maximum, and this firmware asks for 223 B
(`OTA_UPGRADE_MAX_DATA_SIZE`).

The pump stays locked for the whole transfer, so pick a time when the plant can wait —
or simply let the hourly query pick the image up on its own overnight.
3. In the Z2M UI, open the device → **OTA** tab → **Check for new update** →
   **Update**. Or via MQTT:
   ```
   topic:   zigbee2mqtt/bridge/request/device/ota_update/update
   payload: {"id": "<friendly_name_or_ieee>"}
   ```
   Z2M streams the image; the device reboots into it. Progress shows in the OTA tab.

The Z2M external converter for this device lives in `docs/zigbee2mqtt/` and pins the
same manufacturer/model — see it for the full pairing/exposes definition.

### SDK `ota_server` example (bare coordinator)

Flash `esp-zigbee-sdk/examples/esp_zigbee_ota/ota_server` onto a second H2, place the
`.ota` where that example loads it, and form/open the network. When the pump joins,
the server broadcasts an **Image Notify**; on the pump's **Query Next Image** it
serves the image if the file version is higher. Same identity match rules as §2 apply.

---

## 6. Release checklist

- [ ] Bump `CONFIG_PLANT_PUMP_OTA_FILE_VERSION` in `components/plant_pump/Kconfig`
      (> the deployed version) and `ZB_SW_BUILD_ID` to the new semver string.
- [ ] `idf.py reconfigure` — a **newly added** Kconfig symbol is not picked up by a plain
      `idf.py build`, and neither is a changed default while an old `sdkconfig` exists.
      Check the value that actually got built: `grep PLANT_PUMP_OTA build/config/sdkconfig.json`.
- [ ] Build **both** targets and package **both** — the image types differ, and an image
      for the wrong board is a boot failure.
- [ ] Copy the `.ota` files + `ota-index.json` into the Z2M data dir; restart Z2M.
- [ ] Push via Z2M; watch the serial monitor for `OTA start … (pump locked)` →
      `OTA finished — rebooting`, then in the new image
      `image confirmed (healthy and joined) — rollback cancelled`.
- [ ] Confirm the device rejoins and reports the new `swBuildId`, and that
      `program_serial`/rule table survived (the NVS blob is untouched by OTA).
- [ ] Check the event log: `OTA` entries should read START → APPLYING → CONFIRMED.
