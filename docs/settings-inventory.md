# Handheld settings inventory (parity target)

Measured 2026-10-30 ~11:50 Europe/Vienna, read-only via ssh on `msi-claw` (MSI Claw, Linux), and in the Organizer's verified copy
`~/arcanum-native-port-data/handheld/home-michael/` on the Mac (SHA-256 match, 3.1 GB). Paths/versions/hashes only. Full hashes: `manifests/handheld-2026-10-30.sha256`.

## Install
| Item | Value |
|---|---|
| Game root | `~/Games/GOG/Arcanum` (1643 files, 1.7 GB) |
| Base | GOG 1.0.7.4 English (gameId 1207658829, GOG ddrawfix build 77721); installer in `~/Games/GOG/installers/arcanum_of_steamworks_and_magick_obscura/` |
| Clean backup | `~/Games/GOG/Arcanum-GOG-backup-20261022` (79 files; modules: Arcanum.dat, Arcanum.PATCH0, Vormantown.dat, Arcanum/) |
| Mods | UAP 2.0.2 (`Documents/UAP Readme.txt`), High Resolution Patch 1.5 by Drog Black Tooth (`HighRes/WeiDU.log`) — see MODS.md |
| Exe | `Arcanum.exe` 2048000 B sha256 ad7147b5…4134 (UAP+HighRes patched); GOG original 2011136 B 9bd80511…8d52; `HighRes/Backup/0/Arcanum.exe` 41b5a24a…f4 |
| Proton | GE-Proton11-7, prefix `~/Games/GOG/Arcanum-proton`; registry only has HIGHDPIAWARE for Arcanum.exe |
| Saves | `modules/Arcanum/save/Slot0000`, `Slot0001` |

## Launcher (the exact chain to match)
`~/.local/bin/claw-arcanum` → `claw-game-session` (starts antimicrox `--hidden --eventgen uinput --profile ~/.config/antimicrox/arcanum-claw.gamecontroller.amgp`) →
env `WINEDEBUG=-all PROTON_USE_XALIA=0 WINEDLLOVERRIDES=ddraw=b` →
`gamescope --backend wayland -f -W 1920 -H 1200 -w 960 -h 600 -S fit -F linear -r 60 --default-touch-mode 1 -- claw-classic-inner ./Arcanum.exe`.
`claw-classic-inner` runs `~/.local/share/claw-classics-touch/claw_arcanum_session.py` (+ `claw_touch_x11.py --two-finger-right-click`, `arcanum_cursor.py`, `touch_gestures.py`).
Launcher list entry: `pc.games.txt` "Arcanum (UAP 2.0.2)". State logs: `~/.local/state/claw/arcanum`.

**Render/scaling parity (D-006):** game renders 960x600x32 → gamescope fit to 1920x1200 = exact 2x, linear filter, 60 Hz cap, fullscreen.
Note `ddraw=b` = Wine's builtin ddraw; the DDrawCompat 0.5.3 `ddraw.dll` in the game root (same hash as GOG backup) is therefore **not loaded**; HighRes's own ddraw wrapper is off (`DDrawWrapper 0`).

## HighRes/config.ini (sha256 6598bc38…29da)
Basic: Width 960, Height 600, BitDepth 32, DialogFont 2, LogbookFont 1, MenuPosition 1, MainMenuArt 2, Borders 1.
Graphics: Windowed 0, Renderer 0 (software), DoubleBuffer 1, DDrawWrapper 0, ShowFPS 0.
Advanced: ScrollFPS 60, ScrollDist 30, PreloadLimit 60, BroadcastLimit 20, Logos 1, Intro 1.

## DDrawCompat.ini (inactive, see above)
AlignSysMemSurfaces on, AltTabFix noactivateapp, CpuAffinity 1, CpuAffinityRotation on, LogLevel none.

## arcanum.cfg (sha256 0afdbbe5…1b34)
always run 0, turn-based 0, fast turn-based 0, auto attack 1, combat taunts 1, music/voice/effects 5, follower skills 1, float speed 2,
text floaters 1, text duration 6, object lighting 1, shadows 0, splash 1, difficulty 1, violence filter 0, brightness 0.

## Timing-relevant
gamescope `-r 60`; ScrollFPS 60 / ScrollDist 30; game clock uses WINMM `timeGetTime/timeBeginPeriod` (see re/FINDINGS.md); real-time default, turn-based toggle on Start.

## Input
antimicrox profile `arcanum-claw.gamecontroller.amgp` 13197 B sha256 d274f1fb…ed59. Touch device `NVTK0603:00 0603:F200`.
| Input | Main | Holding RB |
|---|---|---|
| Right stick | pointer | – |
| Left stick | camera (arrows) | – |
| A / RT | left click (hold = drag) | – |
| LT | right click | – |
| B | Esc | – |
| X | inventory | quicksave F7 |
| Y | map | quickload F9 |
| Start | real-time/turn-based | touch keyboard |
| Back | options | followers come closer |
| LB | Shift (stand + attack) | Ctrl run-click |
| L3 | end turn | followers attack |
| R3 | ready weapon | center on player |
| D-pad | quickslots 1-4 | character/journal/rest/crafting |
| Home | Claw launcher | – |
Touch: tap = click; hold ~0.2 s then move = drag; two-finger tap within ~0.33 s = right click; mapped into game cursor coordinates.
