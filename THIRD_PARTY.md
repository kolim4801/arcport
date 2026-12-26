<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Third-party code

Vendored third-party source, kept **byte-for-byte upstream** (do not edit in
place; re-fetch to update). Each entry lists name, version/commit, licence and
URL. Licences must be GPL-3.0-compatible (LEGAL.md §2; D-004/D-033). Game data
and binaries are never vendored (LEGAL.md §6).

| Component | Version / commit | Licence | Upstream | Vendored at | Used by |
|---|---|---|---|---|---|
| minimp3 (`minimp3.h`) | commit `ea99364f61c14656440e8d77e9c233ccf3124633` (2024) | CC0 1.0 (public domain) | https://github.com/lieff/minimp3 | `third_party/minimp3/` | `src/core/mp3_stream.c` (B-012 music decode) |

## minimp3
- A single-header MP3 decoder; we use only `minimp3.h` (the core frame decoder),
  not `minimp3_ex.h`. CC0 is a public-domain dedication, GPL-compatible.
- Fetched unmodified from the pinned commit with `curl` from the official
  upstream (`raw.githubusercontent.com/lieff/minimp3/<commit>/minimp3.h` and
  `/LICENSE`); the licence text ships alongside at `third_party/minimp3/LICENSE`.
- sha256 as vendored (verify after any re-fetch):
  - `minimp3.h` = `57e437c5c1f0e8b243885d3929c8973b5e6c778451e0100ab4251d19915cb3ad`
  - `LICENSE`   = `6a1ee543e5282cd9061881edf462e6fdab181f328da71fc2c9a6950a80e94d01`
- The implementation is compiled in exactly one TU (`mp3_stream.c`, with
  `MINIMP3_IMPLEMENTATION`); its warnings are suppressed locally via pragmas so
  the header itself stays unedited under the project's `-Werror`.
- minimp3's internal IMDCT is float, so bit-exact cross-architecture decode is
  not claimed for the decoder; the integer resampler + mixer around it are
  deterministic (see `src/core/resample.c`, `src/core/audio_mix.c`).
