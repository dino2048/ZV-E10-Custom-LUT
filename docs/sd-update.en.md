# SD Card Import and Bundle Packing

[中文](sd-update.md) | English

## Import on the camera

1. Create a `ZVC/` folder at the root of your SD card and copy the [default bundle](../looks/README.en.md) or your own packed `.bin` files into it. The camera lists up to 12 valid candidate bundles.
2. Insert the card, power on, open the seventh menu tab (`Custom`), and select `Import LUT from SD` (`从SD卡导入LUT` / `從SD卡匯入LUT` in Chinese UI).
3. Highlight a bundle and press `OK` to import, or press `MENU` to exit. When only one bundle is present, the list adds a `Cancel` item.
4. After a successful import, the camera switches to Off (`关闭 LUT`), resets Contrast, Highlights, Shadows, Fade, Saturation, and Sharpness to zero for all looks, and sets Strength to 100%. Return to the look selector to enable the new looks; the imported bundle persists across reboots.

Canceling or failing validation leaves the current bundle untouched. FAT32 cards are read via a read-only file access path, and unmounted exFAT cards are read by the plugin's read-only exFAT parser. 128 GB exFAT layouts and file offsets beyond 4 GiB are covered in ARM emulation tests.

## Pack your own bundle from `.zvelook` recipes

Downloaded `.bin` bundles can be imported directly. To build a custom bundle from individual `.zvelook` recipes, run the packer from the repository root. Arguments determine the display order in the camera (1–18 looks per bundle):

```powershell
python -B tools/pack_bundle.py --output my-daily-looks.bin `
  .\my-looks\look-a.zvelook `
  .\my-looks\look-b.zvelook
```

Copy `my-daily-looks.bin` into `ZVC/` on your SD card. Every `look_id` inside a bundle must be unique. The packer seals both individual entries and the full bundle with CRC32 checksums, which the camera verifies before applying.

The list shows v2 bundles with `coef24` in every entry. The camera rereads and verifies the file after confirmation. The next time you open the list, a file matching the last successfully imported filename appears first. Press OK to import. See the [build instructions](../CONTRIBUTING.en.md) for converting an existing fixed bundle on your computer. [Field requirements](../tools/zve10_look_schema.py)

Imports are not limited per boot. The plugin keeps only the current and the previous 5×9×9 grid buffer and releases older ones after a later successful import. Switching looks inside the current bundle works as before. In the rare environment where memory cannot be released, it falls back to 12 successful imports per cold boot and reports "grid buffer full" when that limit is reached.
