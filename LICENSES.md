<!-- SPDX-License-Identifier: CC-BY-4.0 -->
# Licence overview

This file summarises the licences that apply to this repository and its
release artefacts. The full legal notes live in `LEGAL.md`; third-party
provenance details in `THIRD_PARTY.md`.

| Scope | Licence | Full text | Notes |
|---|---|---|---|
| `src/`, `tests/`, `tools/`, `cmake/`, `packaging/` (all original code) | GPL-3.0-or-later | [`LICENSE`](LICENSE) | Clean-room implementation; no original game code or data (LEGAL.md §3). |
| `docs/`, `README.md`, this file, other documentation | CC BY 4.0 | [`LICENSE-docs`](LICENSE-docs) | |
| `third_party/minimp3/` (vendored) | CC0 1.0 (public domain) | [`third_party/minimp3/LICENSE`](third_party/minimp3/LICENSE) | Only vendored third-party code; pinned commit `ea99364f61c14656440e8d77e9c233ccf3124633`, used by `src/core/mp3_stream.c`. See `THIRD_PARTY.md` for sha256 provenance. |

## External dependencies (not bundled, not redistributed as source)

These are system libraries resolved at build time via `find_package`/linker;
release binaries either link them dynamically against the target system or
statically link libraries built separately by the user. They are on the
D-033 dependency allow-list (`libc`, `zlib`, SDL2 optional).

| Dependency | Licence | Use |
|---|---|---|
| SDL2 (optional) | zlib licence | Window/input/audio platform layer (`ARCPORT_WITH_SDL`, `src/platform/`); headless builds drop it entirely. |
| zlib | zlib licence | `.dat` archive decompression in the VFS (D-120). |

Both licences are GPL-3.0-compatible; neither requires additional notices in
our binaries beyond their own terms, and no source of either is vendored in
this repository.

## Bundled notices

- **minimp3** (`minimp3.h`, CC0 1.0): compiled in exactly one translation
  unit (`src/core/mp3_stream.c` with `MINIMP3_IMPLEMENTATION`). CC0 is a
  public-domain dedication requiring no attribution, kept unmodified with its
  upstream `LICENSE` alongside (`third_party/minimp3/LICENSE`).

No other third-party code, game data, or mod files are committed or shipped
(LEGAL.md §5/§6). The game data consumed at runtime belongs to the user's own
copy and is never redistributed with this project.
