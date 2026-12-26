# Mods (always installed, D-008)

| Mod | Version | Author / source | Evidence on handheld |
|---|---|---|---|
| Unofficial Arcanum Patch (UAP) | 2.0.2 (2020-06) | Drog Black Tooth — https://terra-arcanum.com/drog/uap.html ; mirrors https://www.moddb.com/games/arcanum/downloads/unofficial-arcanum-patch-v091225 (ArcanumUnofficialPatchV2.0.2.exe, 508253841 B, md5 5174fcb0950214cd75f6edf733f6c828), https://www.nexusmods.com/arcanumofsteamworksandmagickobscura/mods/26 | `Documents/UAP Readme.txt` line 1; exe string "Unofficial Patch 2.0.2" |
| High Resolution Patch | 1.5 (WeiDU install) | Drog Black Tooth, part of UAP; needs exe 1.0.7.4 EN | `HighRes/WeiDU.log`, `HighRes/config.ini` |
| UAP component: Race Mod | (UAP) | | playable Orcs, Ogres, Dark Elves; `ArcanumXRaces.dat` |
| UAP: restored beta content | (UAP) | | `ArcanumXBeta*.dat`, `ArcanumXAnims*.dat`, `ArcanumXAmbient.dat` |
| UAP: HQ music, town maps, level cap 100 | (UAP) | | `data/sound/music` 26 mp3, `Arcanum5.dat`, PATCH1 |
| Official mini-modules (bundled by UAP) | – | Troika | modules/ BuriedSecrets, Deathmatch, Dusty Dunes, Hellgate, Time, Woodmir Race, LostDungeonofSouls (+ Vormantown from GOG) with `*.PATCH9` |
| UAP: No XP Per Hit | **off** | | normal XP (CLAW-CONTROLS.md) |
| UAP: Master Educator | **off** | | normal training rules |
| DDrawCompat | 0.5.3 | narzoul (GOG-bundled) | present, not loaded (`ddraw=b`) — not needed natively |

Load order seen on disk (to be confirmed by spec, B-004): root `Arcanum1..5.dat`, `ArcanumX*.dat`, `ArcanumZHighRes*.dat`, `tig.dat`; `modules/<m>.dat` + `.PATCH0/1/9`; loose `data/` (1358 protos, `art/missing.dat`), `modules/Arcanum/` (85 maps, 8 movies).
UAP-modified exe: 234 patched code runs / 1940 B in `.text`, 1001 B in `.data` vs GOG exe (re/FINDINGS.md §5). Natively we reimplement those behaviours; the patched exe is never needed at runtime.
Tools present (not used): WorldEd.exe, ScrMaker.exe, RemoveProtos.exe, weidu.exe.
