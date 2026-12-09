# SD Card Import and Bundle Packing

[中文](sd-update.md) | English

## Import on the camera

1. Create a `ZVC/` folder at the root of your SD card and copy preset or custom `.bin` packs into it. The list sorts filenames naturally, with `Look2.bin` before `Look10.bin`. [Preset bundles](../looks/README.en.md)
2. Insert the card, power on, open the seventh menu tab (`Custom`), and select `Import LUT from SD` to open the full-screen list.
3. Each page shows up to six rows. Use Left and Right to move through longer lists. Select a pack to save it by filename and activate it immediately. Choose `Import All` at the top of the first page to import in list order and replace matching filenames. If the next new pack would exceed the 18-pack limit, import stops and shows how many were copied. A batch keeps the current pack active and reloads it if its file was replaced.
4. The import result stays on screen until you press `OK` or `MENU`. Press `MENU` on a full-screen subpage to go back one level and restore the previous cursor position.

Opening `Manage LUT Packs` goes straight to the page containing the active pack and highlights it. An asterisk marks the active pack, whose name also appears beside the entry on the seventh tab. With at least two packs stored, `Delete LUT Pack...` appears at the end of the list. Select an inactive pack and confirm. After deleting a pack, the camera returns to the management list.

In `Custom LUT`, press `OK` or half-press the shutter to save your look selection and adjustments. The camera remembers the last selection, including Off, for the 32 most recently used pack contents. Switching back or reimporting an identical pack restores that selection. Packs without a valid record start with the LUT off. These records are stored in `/setting/zvc/pack_sel.bin`.

Identical looks share their six adjustments and Strength across packs. Switching packs restores the saved Sharpness value, which the camera applies through the native preview path in `Custom LUT`. A look without a record starts at zero adjustments and 100% Strength. The 256 most recently used adjustments are stored in `/setting/zvc/look_adj.bin`, and existing 128-entry files upgrade automatically. Deleting a pack preserves both kinds of records. Include both files in your backup.

Canceling or failing validation leaves the current bundle untouched. FAT32 cards are read via a read-only file access path, and unmounted exFAT cards are read by the plugin's read-only exFAT parser. 128 GB exFAT layouts and file offsets beyond 4 GiB are covered in ARM emulation tests.

## Pack your own bundle from `.zvelook` recipes

Downloaded `.bin` bundles can be imported directly. To build a custom bundle from individual `.zvelook` recipes, run the packer from the repository root. Arguments determine the display order in the camera (1–18 looks per bundle):

```powershell
python -B tools/pack_bundle.py --output my-daily-looks.bin `
  .\my-looks\look-a.zvelook `
  .\my-looks\look-b.zvelook
```

Copy `my-daily-looks.bin` into `ZVC/` on your SD card. Every `look_id` inside a bundle must be unique. The packer seals both individual entries and the full bundle with CRC32 checksums, which the camera verifies before applying.

The list shows valid v2 bundles with `coef24` in every entry. The camera rereads and verifies each file before importing it. You can convert an existing fixed bundle on your computer. [Build instructions](../CONTRIBUTING.en.md) · [Field requirements](../tools/zve10_look_schema.py)

Imports are not limited per boot. The plugin keeps only the current and the previous 5×9×9 grid buffer and releases older ones after a later successful import. Switching looks inside the current bundle works as before. In the rare environment where memory cannot be released, it falls back to 12 successful imports per cold boot and reports "grid buffer full" when that limit is reached.
