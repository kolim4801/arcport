# VIM1S launcher cover for Arcanum

Put `cover.png` in the port package, **next to `launch.sh`**, so it is
installed as `/mnt/games/games/Arcanum/cover.png` on the SD card. The VIM1S
launcher shows it on the game's tile in the Games section. No cover file =
plain text tile.

| | |
|---|---|
| Version | **v2 (2026-11-26)** |
| File | `cover.png` (exact name, lower case) |
| Size | **320 x 160 px** |
| Format | PNG, 8-bit/color RGB, non-interlaced |
| Bytes | 38263 |
| sha256 | `13e202ac7684963f09e332940cd5d15c5be7d9f812df4efb8995850ae8e3b4a9` |
| Other modes | the launcher rescales once at load (centre crop, aspect kept) |
| Safe area | top 38 px are darkened for the "[SD]" badge and game name |
| Licence / content | Clean-room original pixel-art tech-train & arcane-obelisk scene (no game box art, logos, or trademarks, licensed GPL-3.0-or-later). |

Do not convert to AVIF: on the VIM1S it decodes 4-15x slower and needs libavif +
libdav1d, which the musl rootfs does not have.

Installer: copy it verbatim (no re-encoding). Keep it outside any save/settings
directory so updates may overwrite it.
