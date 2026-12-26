# SA-01 · VFS: DAT archive layout + overlay/search order

Facts-only spec (LEGAL §3) for B-004. Impl team builds the reader from this doc + ArcNET.
Sources: ArcNET (MIT, `Bia10/ArcNET`, licence verified via GitHub API 2026-10-30 — the real ArcNET),
observation file `gamedata/obs/vfs-observation.txt` (sizes + last 28 B of every archive in Ziji's
install, module listing, loose `data/` counts, `arcanum.cfg`), `docs/re/FINDINGS.md §4`.
`iamkisly/ArcanumFileFormats` (GPL-3.0) has **no** DAT reader → not a source here. No game bytes
beyond the footer tails already in the observation. All integers little-endian.

## 1. Container layout (`*.dat`, `*.PATCHn` — one format)
File = `[data blobs] [S:u32] [entry table] [footer:28]`. The last 28 B are the footer; everything
else is found by walking back from it.

| Region | Position | Field | Notes |
|---|---|---|---|
| footer | `L-28 .. L-13` | GUID (16 B) | per-archive GUID (`ole32 CoCreateGuid`, FINDINGS §2); reader may ignore |
| footer | `L-12` | `magic` u32 | `1TAD`=0x44415431 (all observed) or ` TAD`=0x44415420; else not a DAT |
| footer | `L-8`  | `name_table_size` u32 | malloc hint only (ArcNET ignores) |
| footer | `L-4`  | `entry_table_offset` V u32 | bytes from entry-table region start to EOF |
| size   | `L-4-V` | `S` u32 | start offset of entry-table region = `L-V`; `baseOffset = L-S-V` (=0 in every observed archive) |
| table  | `L-V`, len `V-28` | `count` i32, then `count` entries | directory of the archive |
| data   | `baseOffset + entry.offset` | raw/zlib bytes | first bytes of Arcanum1.dat = `78 da` (zlib) |

### Entry record (repeated `count` times, as ArcNET reads it)
| Type | Field | Notes |
|---|---|---|
| i32 | `name_len` | byte length of the name field |
| u8[name_len] | `name` | NUL-terminated ASCII; `\` separators; bytes after first NUL = padding |
| u32 | *(reserved)* | skipped by ArcNET; purpose unconfirmed → **SPIKE V4** |
| u32 | `flags` | `0x1` Plain (stored), `0x2` Compressed (zlib), `0x400` Directory |
| i32 | `size_unpacked` | decompressed size |
| i32 | `size_packed` | stored/compressed size in archive |
| i32 | `offset` | data offset, relative to `baseOffset` |

- **Compression:** `0x2` = zlib stream (2-byte header `78 xx` + deflate + adler32). `0x1` = stored, `size_packed == size_unpacked`.
- **Directory entries:** `flags & 0x400` → pseudo-entry, no data; skip when building the file map.
- **Paths:** case-insensitive lookup; normalise `/`→`\` before compare (ArcNET `OrdinalIgnoreCase`).
  Runtime-only flags seen in ArcNET (`0x100` InArchive, `0x200` Overridden-by-loose, `0x800` .dat.ignore) are **not** on-disk fields.
- **Tolerated oddities (impl-raised, spec team to confirm):** this doc describes names as NUL-terminated and
  `flags` as exactly `0x1`/`0x2`/`0x400`, but does not state what to do if a name field holds no NUL within
  `name_len`, or if an entry carries other/combined flag bits. The reader does **not** reject these (dropping
  them could discard valid data this doc has not yet pinned down); it keeps the entry and counts it
  (`dat_stats.names_unterminated` / `.flags_unexpected`, surfaced by `arcport-vfs verify`). Open spikes V6/V7.

## 2. Footer verification (arithmetic from the observation)
`tableSizePos = L-4-V` must land inside the file; magic must be `1TAD`.
Checked on **all 37** archive/PATCH lines — all pass; `unins000.dat` is the only reject (Inno Setup
uninstaller, not a DAT). Worked examples:

| Archive | L | GUID (16 B) | magic | name_tbl_sz | V=entry_tbl_off | `L-4-V` |
|---|---|---|---|---|---|---|
| Arcanum4.dat | 447614 | 330b…33af | 1TAD | 3451 | 6699 | 440911 ✓ |
| tig.dat | 57149 | aa7b…0e61 | 1TAD | 413 | 1117 | 56028 ✓ |
| modules/Arcanum.PATCH9 | 142998774 | 0ef5…d8e0 | 1TAD | 2738618 | 4211554 | 138787216 ✓ |
| unins000.dat | 1758000 | — | 0x00001600 | — | 4278278400 | −4.3e9 ✗ reject |

## 3. PATCH0/1/9 = same container?
**Yes.** `modules/<m>.PATCHn` have the identical 28-B `1TAD` footer and parse as normal DAT archives
(verified for Arcanum.PATCH0/1/9 and every `.PATCH9`). The suffix digit is an **overlay priority**, not
a format difference. Only `modules/Arcanum` has PATCH0+PATCH1+PATCH9; all other modules have just PATCH9.

## 4. Search / overlay order (later-wins)
A virtual path is resolved by overlaying these layers; a later layer wins. Backslash paths,
case-insensitive throughout.

| # | Layer | Member set (Ziji's install) | Order within layer |
|---|---|---|---|
| 1 | root `arcanum*.dat` | Arcanum1-4 (base) + Arcanum5, ArcanumX*(11), ArcanumZ*(2) (UAP) | by name; UAP's X/Z prefixes sort after 1-4 → override. Exact rule = **SPIKE V1** |
| 2 | `tig.dat` | tig.dat | TIG shell/UI art |
| 3 | module base | `modules/<m>.dat` | one active module (`Arcanum`) |
| 4 | module patches | `modules/<m>.PATCH0,1,9` | ascending n, higher wins (0<1<9). Exact rule = **SPIKE V2** |
| 5 | loose module dir | `modules/<m>/` (e.g. `modules/Arcanum/maps/...`) | filesystem |
| 6 | loose `data/` | `data/{art,proto(1358),sound(27),Players,TIGCache}` | filesystem |

- **Loose vs archive precedence** (layers 5-6 vs 1-4): ArcNET models loose files shadowing archive
  entries (`Overridden` flag) and `.dat.ignore` suppression, implying disk-first. Exact precedence and
  whether it is per-file or per-root = **SPIKE V3**.
- Save/write path is out of scope for the reader. Names only (FINDINGS §4): per-save `%s\%s-{GUID}.dat`,
  `Save\Current\maps\%s\{Anim,TimeEvent}.dat`, `modules\<m>\save\slot*.*`, `.gsi`. Spec'd in SA-17.

## 5. Synthetic test vector (build in a unit test; derived only from §1)
113-byte archive, two entries. baseOffset=0, V=94, S=19. Round-trips with the §1 algorithm.
`a.txt` = stored "Hi"; `b\c.txt` = zlib "Hello".

```
offset bytes                             meaning
00     48 69                             "Hi"                 (a.txt data, stored)
02     78 9c f3 48 cd c9 c9 07 00        zlib("Hello") ...
0b     05 8c 01 f5                       ... (13 B total)
0f     13 00 00 00                       S = 19   (= L-V = entry-table start)
13     02 00 00 00                       count = 2
17     06 00 00 00                       name_len = 6
1b     61 2e 74 78 74 00                 "a.txt\0"
21     00 00 00 00                       reserved
25     01 00 00 00                       flags = 0x1 (stored)
29     02 00 00 00                       size_unpacked = 2
2d     02 00 00 00                       size_packed = 2
31     00 00 00 00                       offset = 0
35     08 00 00 00                       name_len = 8
39     62 5c 63 2e 74 78 74 00           "b\c.txt\0"
41     00 00 00 00                       reserved
45     02 00 00 00                       flags = 0x2 (zlib)
49     05 00 00 00                       size_unpacked = 5
4d     0d 00 00 00                       size_packed = 13
51     02 00 00 00                       offset = 2
55     00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f   GUID (16 B)
65     31 54 41 44                       magic "1TAD"
69     0e 00 00 00                       name_table_size = 14 (hint)
6d     5e 00 00 00                       entry_table_offset V = 94
```
Expected: `a.txt`→"Hi", `b\c.txt`→"Hello"; lookup of `B\C.TXT` and `b/c.txt` resolves the same entry.

## 6. Spikes (unknowns + how to observe)
| ID | Unknown | Observation method |
|---|---|---|
| V1 | Root `arcanum*.dat` enumeration order (alphabetical? numeric? FindFirstFile?) | Put the same path (e.g. a tig art id) with distinct bytes in two root dats; run original under Proton; see which renders. Rename to probe sort rules. |
| V2 | PATCH `n` ordering + does a higher patch fully replace or merge per-file | Add the same path to PATCH0 and PATCH9 of a throwaway module; observe which wins. |
| V3 | Loose-file vs archive precedence (disk-first? per-file override? scope of `.dat.ignore`) | Drop a loose `data/<path>` that also exists in a dat; run original; see if the loose copy is used. |
| V4 | Purpose of the reserved u32 per entry (ArcNET skips it) | Dump the field across many entries from Ziji's archives (box-only, facts→docs); check if constant/zero. |
| V5 | ` TAD` (0x44415420) vs `1TAD` variant meaning (none observed in this install) | Note if any GOG/CD-only archive carries ` TAD`; compare reader behaviour under original. |
| V6 | Is a file entry whose name field has **no NUL** within `name_len` valid (name = whole field) or corrupt? Reader keeps it and counts `dat_stats.names_unterminated`. | Count via `arcport-vfs verify` on Ziji's install; if any real entry trips it, decide keep-vs-reject with the spec team. |
| V7 | Are on-disk `flags` always exactly `0x1`/`0x2`/`0x400`, or do real entries carry other/combined bits? Reader keeps non-dir entries with other flags (read as stored unless `0x2`) and counts `dat_stats.flags_unexpected`. | Same verify counter on the real install; if nonzero, dump the distinct flag values (box-only) for the spec team. |
