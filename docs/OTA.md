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

These three fields form the OTA image header and gate whether the device accepts an
image. They are defined in `zigbee_device.c` and **must match** the values baked
into the running firmware:

| Field | Value | Where |
|---|---|---|
| Manufacturer code | `0x131B` | `OTA_UPGRADE_MANUFACTURER` (== `PUMP_MANUF_CODE`) |
| Image type | `0x1011` | `OTA_UPGRADE_IMAGE_TYPE` |
| File version (current) | `0x01010100` | `OTA_UPGRADE_FILE_VERSION` |
| HW version | `0x0101` | `OTA_UPGRADE_HW_VERSION` |
| Max data size / chunk | `223` | `OTA_UPGRADE_MAX_DATA_SIZE` |

**The new image's file version MUST be strictly greater than the version the device
is currently running**, or the server won't offer it (Query-Next-Image is rejected).
Bump `OTA_UPGRADE_FILE_VERSION` in `zigbee_device.c` for every release, and pass the
*same, higher* value as `-v` to the packaging tool (§3) so that after the update the
device reports the new version and won't loop-download.

> The Z2M/Basic-cluster identity strings are `manufacturerName = "ilia-ae"` and
> `modelID = "M5NanoH2.PlantPump"` (`ZB_MANUF_NAME` / `ZB_MODEL_NAME`). Keep the Z2M
> converter's `zigbeeModel`/`vendor` in sync with these.

---

## 3. Produce the `.ota` file

1. Build the new firmware as usual (`docs/BUILD.md`). The app binary is
   `build/m5nanoh2_plant_pump.bin`.

2. Wrap it in the Zigbee OTA container with the SDK's **`image_builder_tool.py`**
   (ships in `esp-zigbee-sdk/tools/image_builder_tool/`). All numeric args accept
   `0x…` hex.

```bash
# From the repo root, after a build. Adjust the path to your esp-zigbee-sdk checkout.
python "$IDF_PATH/../esp-zigbee-sdk/tools/image_builder_tool/image_builder_tool.py" \
    -c   m5nanoh2-plant-pump.ota \      # -c/--create: output OTA file
    -m   0x131B \                       # -m/--manuf-id:   manufacturer code
    -i   0x1011 \                       # -i/--image-type: image type
    -v   0x01010101 \                   # -v/--version:    file version (> device's current!)
    --min-hw-ver 0x0101 --max-hw-ver 0x0101 \
    -f   build/m5nanoh2_plant_pump.bin  # -f/--tag-file:   the app binary to embed
```

Tool arguments (from `image_builder_tool.py`): required `-c/--create`,
`-v/--version`, `-m/--manuf-id`, `-i/--image-type`, `-f/--tag-file`; optional
`-s/--stack-version` (default 2), `--min-hw-ver` / `--max-hw-ver`,
`--upgrade-dest` (target EUI64), `-t/--tag-id`. The tool emits a standard
`.ota` (OTA Upgrade Image) file.

> If you don't have the SDK checked out separately, it's the same tool referenced by
> the `esp_zigbee_ota/ota_server` example. The managed-component copy under
> `managed_components/espressif__esp-zigbee-lib*/` does **not** include this host
> tool — clone `espressif/esp-zigbee-sdk` (pin `02e71c61`, the classic v1.x line) to
> get it.

---

## 4. On-device verification (required — do not skip)

Because `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`, the freshly-flashed slot boots in
`ESP_OTA_IMG_PENDING_VERIFY` state. The bootloader will **roll back** to the previous
slot on the next reset **unless the new firmware confirms itself healthy** by calling:

```c
esp_ota_mark_app_valid_cancel_rollback();   // only after a real self-check passes
```

Call this after the new image has actually proven it works — the sane gate here is
**"the Zigbee stack re-joined the network and EP10 is responsive"**, plus a
`pump_control` self-check. Do **not** mark valid unconditionally at the top of
`app_main`; that defeats rollback. If the new build crash-loops or fails to rejoin,
never marking it valid is exactly what triggers the automatic revert to the known-good
slot.

The device side of the transfer (`zigbee_device.c::on_ota_value()`) already:
`esp_ota_begin` on `START` → `esp_ota_write` per `RECEIVE` chunk → on `FINISH`
`esp_ota_end` (validates the image), `esp_ota_set_boot_partition`, then `esp_restart`.
The **valid/rollback confirmation above is the piece that must run in the new image**
after reboot — verify it exists before shipping an OTA-critical release.

---

## 5. Pushing the image from a coordinator

### Zigbee2MQTT

1. Copy `m5nanoh2-plant-pump.ota` somewhere Z2M can read (e.g. its data dir).
2. Register it in a local OTA index override so Z2M matches it by
   `manufacturerCode 0x131B` + `imageType 0x1011` + the file version. In
   `configuration.yaml`:
   ```yaml
   ota:
     zigbee_ota_override_index_location: my_ota_index.json
   ```
   `my_ota_index.json` (array) entries carry `url`/local `path`, `manufacturerCode`,
   `imageType`, `fileVersion`, `manufacturerName: ["ilia-ae"]`. Match the fields to
   what `image_builder_tool.py` wrote.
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

- [ ] Bump `OTA_UPGRADE_FILE_VERSION` in `zigbee_device.c` (> the deployed version).
- [ ] `idf.py build`.
- [ ] Package with `image_builder_tool.py`, passing the **same** new `-v`.
- [ ] Confirm the new image calls `esp_ota_mark_app_valid_cancel_rollback()` only
      after a real post-boot self-check (§4).
- [ ] Push via Z2M; watch the monitor for `OTA start` → `OTA finished — rebooting`,
      then confirm the device rejoins and reports the new version.
