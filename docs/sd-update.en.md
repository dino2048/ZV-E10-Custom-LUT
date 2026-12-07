# SD Card Import and Bundle Packing

[中文](sd-update.md) | English

## Import on the camera

1. Create a `ZVC/` folder at the root of your SD card and copy preset or custom `.bin` bundles into it. The camera shows the first 12 valid bundles in natural order. For larger lists the title includes a count, for example `Import LUT from SD (12/17)`. [Preset bundles](../looks/README.en.md)
2. Insert the card, power on, open the seventh menu tab (`Custom`), and select `Import LUT from SD`.
3. Highlight a bundle and press `OK` to replace the active bundle, or press `MENU` to exit. When only one bundle is present, the list adds a `Cancel` item.
4. After replacement, the camera selects `Off`, resets the six adjustments in the new bundle to zero, and sets Strength to 100%. Return to `Custom LUT` to choose a new look. Press `OK` to save or half-press the shutter to save the current preview and exit.

Canceling or failing validation leaves the current bundle untouched. FAT32 cards are read via a read-only file access path, and unmounted exFAT cards are read by the plugin's read-only exFAT parser. 128 GB exFAT layouts and file offsets beyond 4 GiB are covered in ARM emulation tests.

## Pack your own bundle from `.zvelook` recipes

Downloaded `.bin` bundles can be imported directly. To build a custom bundle from individual `.zvelook` recipes, run the packer from the repository root. Arguments determine the display order in the camera (1–18 looks per bundle):

```powershell
python -B tools/pack_bundle.py --output my-daily-looks.bin `
  .\my-looks\look-a.zvelook `
  .\my-looks\look-b.zvelook
```

Copy `my-daily-looks.bin` into `ZVC/` on your SD card. Every `look_id` inside a bundle must be unique. The packer seals both individual entries and the full bundle with CRC32 checksums, which the camera verifies before applying.

The list shows valid v2 bundles with `coef24` in every entry. The camera rereads and verifies the file after confirmation. A bundle shows a selection dot in its sorted position when its filename matches the last import and both its CRC and contents match the active on-camera bundle. You can convert an existing fixed bundle on your computer. [Build instructions](../CONTRIBUTING.en.md) · [Field requirements](../tools/zve10_look_schema.py)

Imports are not limited per boot. The plugin keeps only the current and the previous 5×9×9 grid buffer and releases older ones after a later successful import. Switching looks inside the current bundle works as before. In the rare environment where memory cannot be released, it falls back to 12 successful imports per cold boot and reports "grid buffer full" when that limit is reached.
