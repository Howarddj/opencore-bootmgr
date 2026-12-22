# opencore-bootmgr

An EFI boot option manager that runs as an **OpenCore Tool**. It edits the firmware's
`Boot####` / `BootOrder` NVRAM variables from the OpenCore picker, so you can fix boot
entries without an OS or a UEFI shell. About 220 KB, x86_64.

It has a graphical UI in the same style as [opencore-partmgr](https://github.com/Howarddj/opencore-partmgr): a boot-order strip, a table with on/off switches, dialogs, mouse/trackpad support, and a light or dark theme that follows OpenCore. It falls back to a text UI when there is no graphics output or the screen is smaller than 800x560.

## Features

- Graphical UI that works fully from the keyboard: every button shows its key. The mouse or trackpad is optional: click a row to select it, click the switch to enable or disable, drag a segment of the boot-order strip to reorder, or use the buttons. The arrow only appears once the pointer has moved
- Light or dark, following OpenCore (`PickerVariant` Chardonnay is light; otherwise the picker background colour decides)
- List every `Boot####` entry in BootOrder order, with description and full device path
- Reorder (`[` / `]` or PgUp / PgDn), enable/disable (Space), add to / remove from BootOrder (`O`)
- Rename (`R`) and delete (`Del` / `X`), including dangling BootOrder items whose variable is gone
- Add entries: scan the `\EFI` folder of every FAT volume for boot loaders (Windows, GRUB, rEFInd, systemd-boot, OpenCore, fallback; entries you already have are hidden), or browse any volume for an `.efi`
- `Enter` boots an entry right now; `N` sets / clears one-shot `BootNext` (offers a restart)
- Backup (`B`) and restore (`I`) of the whole boot configuration to a file on the volume the tool was started from. A snapshot (`\BootMgr.auto.bak`) is also written automatically before the first change of every session
- The OpenCore entry (detected by its path or name) is highlighted; disabling or deleting it asks for extra confirmation

## Install

1. Build (`make`, needs `gnu-efi`; `pacman -S gnu-efi` on Arch) or take `BootMgr.efi` from a release.
2. Copy it to `EFI/OC/Tools/BootMgr.efi`.
3. Add to `config.plist` under `Misc > Tools`:

```xml
<dict>
    <key>Arguments</key><string></string>
    <key>Auxiliary</key><false/>
    <key>Comment</key><string>Boot Option Manager</string>
    <key>Enabled</key><true/>
    <key>Flavour</key><string>Auto</string>
    <key>FullNvramAccess</key><true/>
    <key>Name</key><string>Boot Option Manager</string>
    <key>Path</key><string>BootMgr.efi</string>
    <key>RealPath</key><true/>
    <key>TextMode</key><true/>
</dict>
```

`tools-entry.plist` in this repo has the same entry. If you set `Auxiliary` to true, make sure `Misc > Boot > HideAuxiliary` does not hide it.

## OpenCore NVRAM caveat

If `UEFI > Quirks > RequestBootVarRouting` is on, OpenCore redirects `Boot####` writes into its own
vendor GUID while it runs. `FullNvramAccess` is meant to give a tool the real variables; check your
OpenCore version's `Configuration.pdf` for the exact behaviour. If a change appears to apply but is gone after
a restart, this is the first thing to check. This has been tested against OVMF in QEMU
(see `tests/`), not yet on real OpenCore hardware, so **take a `B` backup before your first real edit**.

## Arguments

Set in the tool entry's `Arguments` string; combine them with spaces.

| Argument | Effect |
|---|---|
| `text` | use the text UI |
| `nomouse` | no pointer |
| `theme=light` / `theme=dark` | force a theme instead of following OpenCore |

## Keys

| Key | Action |
|---|---|
| Up / Down, Home / End | select |
| `[` `]` or PgUp / PgDn | move in BootOrder |
| Space | enable / disable |
| `O` | add to / remove from BootOrder |
| Enter | boot selected entry now |
| `N` | set / clear BootNext |
| `A` | add entry (scan or browse) |
| `R` | rename |
| Del or `X` | delete |
| `B` / `I` | backup / restore |
| `H` | help |
| Esc or `Q` | exit back to OpenCore |

## Testing

`tests/qemu_drive.py` boots the tool in QEMU + OVMF over the serial console and sends keystrokes
(setup and usage are in the script's docstring; needs `pyte`). Add, move, toggle, rename,
BootNext, delete, backup/restore and persistence across a reboot were exercised this way
(text UI: build with `make EXTRA=-DFORCE_TEXT`). The graphical UI was checked from QEMU screenshots, dark and light
(`make EXTRA=-DFORCE_LIGHT`). Pointer input could not be driven in that emulator, so click, switch and drag handling were
checked with `make EXTRA=-DGUI_SELFTEST`, which feeds a scripted drag, switch click and row click; **real mouse or touchpad
behaviour is untested**. Use `nomouse` or `text` if it misbehaves.

MIT licensed.
