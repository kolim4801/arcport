# Feasibility (2026-10-30)

## Existing work (licences checked via GitHub API 2026-10-30)
| Project | Licence | State | Use for us |
|---|---|---|---|
| [alexbatalov/arcanum-ce](https://github.com/alexbatalov/arcanum-ce) | Sustainable Use License 1.0 (non-commercial, source-available, not OSI) | C, beta, last push 2026-05-26, 175★; CI builds Linux x86/x64/arm64, Windows, macOS, Android, iOS; imports UAP `HighRes/config.ini` (Width/Height/Windowed/ShowFPS/ScrollFPS/ScrollDist/Logos/Intro; [issue #105](https://github.com/alexbatalov/arcanum-ce/issues/105)); uses innoextract on GOG installer | Proof that a native Linux/ARM64 engine running UAP data works. Black-box oracle only (D-003). Ziji may build it privately for personal play (SUL permits personal use) — not part of this repo |
| [Bia10/ArcNET](https://github.com/Bia10/ArcNET) | MIT | C# SDK for DAT, ART, MES, SEC, PRO, MOB, DLG, SCR, saves, HighRes helpers | Format reference (D-004) |
| [Suvitruf/unity-arcanum](https://github.com/Suvitruf/unity-arcanum) | MIT | Unity 6 clean-room, WIP | Ideas; Unity not a fit (no aarch64 Linux player focus, heavy) |
| [OpenArcanum/artviewer](https://github.com/OpenArcanum/artviewer) | MIT | ART viewer | ART format reference |
| [iamkisly/ArcanumFileFormats](https://github.com/iamkisly/ArcanumFileFormats) | GPL-3.0 | format docs | Reference (GPL-compatible) |
| [JordanCpp/ArcanumWorld](https://github.com/JordanCpp/ArcanumWorld) | BSL-1.0 | stale 2023 | Low value |
| vleon1/Arkanum, AxelStrem/ArtConverter, GrognardsFromHell/OpenTemple | no licence | | Facts only |

UAP 2.0.2: https://terra-arcanum.com/drog/uap.html (needs clean English 1.0.7.4, new game). Mirrors in MODS.md.

## Options
| Option | Native? | Legal | Effort | Verdict |
|---|---|---|---|---|
| a) Clean-room C11+SDL2 engine (this repo) | yes | cleanest (GPL, own code, user data) | very high (full RPG engine: 4640 functions in exe) | **chosen (D-001)** |
| b) Wine/Proton + gamescope (status quo) | no | fine | done | stays as reference/oracle |
| c) Fork arcanum-ce | yes | SUL, decompilation-derived; can't be GPL; public release risky | low | rejected for repo (D-003); personal-use build optional (Ziji) |
| d) Static recompilation | yes | ships derived code | high | rejected |

## Verdict
**Feasible but long.** Data formats are well documented by permissive projects; arcanum-ce proves the data runs natively on aarch64 incl. UAP/HighRes.
Risk drivers: script VM + dialogue semantics, combat/AI timing parity, save format (needed for story parity), UAP behaviour patches (234 code runs). Estimate: format layer + map viewer weeks; playable vertical slice months; full parity long-term.
Fastest value path: M1 data layer + renderer at 960x600 parity, M2 walkable maps + input, then scripts/dialogue, combat, saves, co-op.

## Key technical facts (re/FINDINGS.md)
Win32 x86 PE, image base 0x400000, 4640 functions, 3707 strings. Imports: DDRAW (DirectDrawCreateEx), DINPUT, WINMM timer, Miles (mss32 17 fns), Bink (binkw32 10 fns), GDI, no static socket import (TCP layer "TCP-NET"/tig_net loaded dynamically). Internal lib "TIG" (tig_art, tig_window, tig_net, tig_str…).
Native replacements: SDL2 video/input/audio, MP3 via minimp3/dr_mp3, Bink via own decoder or FFmpeg (libavcodec has Bink) — licence check needed (B-012).
