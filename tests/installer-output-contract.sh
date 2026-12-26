#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# ARC-36 (audit #15 rest, LEGAL.md §6b): runtime output contract for
# packaging/linux/install. Error AND success messages must never print
# user-specific full paths, user directories or game file paths — generic
# placeholders (<game-exe>, <game-dir>, <data-dir>, <patch-exe>,
# <launcher-dir>) only. The installer is driven with fake, marker-tagged
# inputs; leaking the scratch prefix, a /home|/root|/Users path or a marker
# basename into stdout/stderr fails.
set -eu
src=${1:?source dir}
inst=$src/packaging/linux/install
[ -f "$inst" ] || { echo "installer-output-contract: installer missing"; exit 1; }

# Scratch honors TMPDIR, never a /tmp tmpfs (project-wide scratch disk).
scratch=${TMPDIR:-${TMPDIR:-/tmp}}
mkdir -p "$scratch" || scratch=.
tmp=$(mktemp -d "$scratch/arc36-installer-out.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

h=$tmp/home   # fake HOME: INSTALL_ROOT/CONFIG_DIR/BIN_DIR land here
pkg=$tmp/pkg  # fake PKG_DIR: VERSION + engine bin + cover only
fake=$tmp/fake # fake user-supplied locations (never created)
mkdir -p "$h" "$pkg/bin" "$fake/gog" "$fake/uap" "$fake/orig"
printf 'v36-contract\n' > "$pkg/VERSION"
printf '#!/bin/sh\n' > "$pkg/bin/arcport"
printf 'PNG36\n' > "$pkg/cover.png"
chmod +x "$pkg/bin/arcport"
cp -f "$inst" "$pkg/install"

run_inst() { # run_inst <expected-rc> <label> <args...>
    want_rc=$1; label=$2; shift 2
    rc=0
    HOME="$h" XDG_DATA_HOME="$h/share" XDG_CONFIG_HOME="$h/config" ARCPORT_COVER_URL="" \
        "$pkg/install" "$@" > "$tmp/out" 2>&1 || rc=$?
    [ "$rc" -eq "$want_rc" ] || { cat "$tmp/out"; echo "rc=$rc want=$want_rc ($label)"; exit 1; }
    if grep -Fq "$tmp" "$tmp/out"; then cat "$tmp/out"; echo "LEAK: scratch path in output ($label)"; exit 1; fi
    if grep -Eq '/(home|root|Users)/' "$tmp/out"; then cat "$tmp/out"; echo "LEAK: user dir in output ($label)"; exit 1; fi
    if grep -Fq 'marker36' "$tmp/out"; then cat "$tmp/out"; echo "LEAK: user basename in output ($label)"; exit 1; fi
}

pin() { # pin <literal> <label> — expected placeholder/message present
    grep -Fq "$1" "$tmp/out" || { cat "$tmp/out"; echo "missing: $1 ($2)"; exit 1; }
}

# 1. no data source given (error): generic usage placeholders only
run_inst 1 no-args
pin 'ERROR: Specify --gog-installer' no-args

# 2. GOG installer missing (error): placeholder instead of the full user path
run_inst 1 gog-missing --gog-installer "$fake/gog/marker36_setup.exe"
pin 'ERROR: GOG installer not found (<game-exe>)' gog-missing

# 3. original dir missing (error)
run_inst 1 orig-missing --original "$fake/orig/marker36game"
pin 'ERROR: Game directory not found (<game-dir>)' orig-missing

# 4. original dir without game data (error): no scratch path in message
mkdir -p "$tmp/nodat"
run_inst 1 orig-empty --original "$tmp/nodat"
pin 'not found inside <game-dir>' orig-empty

# 5. valid data + missing UAP (error after the copy step, prints both messages)
mkdir -p "$tmp/game"
: > "$tmp/game/Arcanum1.dat"
run_inst 1 uap-missing --original "$tmp/game" --uap "$fake/uap/marker36uap.exe"
pin 'Copying verified Arcanum data to <data-dir>' uap-missing
pin 'ERROR: UAP installer not found (<patch-exe>)' uap-missing

# 6. full success incl. console cover: placeholders in every message
mkdir -p "$tmp/console"
printf '#!/bin/sh\n' > "$tmp/console/launch.sh"
run_inst 0 success --original "$tmp/game" --game-dir "$tmp/console"
pin 'Verified game data in <data-dir>' success
pin 'Installed console cover: <game-dir>/cover.png' success
pin 'Created launcher: <launcher-dir>/arcanum-native-port' success
pin 'installed cleanly' success
[ -f "$h/config/arcanum-native-port/settings.cfg" ] || { echo 'settings.cfg missing (success)'; exit 1; }
[ -x "$h/.local/bin/arcanum-native-port" ] || { echo 'launcher missing (success)'; exit 1; }
grep -Fq -- '--game --window' "$h/.local/bin/arcanum-native-port" || { echo 'launcher missing --game --window (success)'; exit 1; }
grep -Fq -- '--widescreen="1"' "$h/.local/bin/arcanum-native-port" || { echo 'launcher missing --widescreen="1" (success)'; exit 1; }
grep -Fq -- '--coop' "$h/.local/bin/arcanum-native-port" || { echo 'launcher missing --coop (success)'; exit 1; }
grep -Fq 'PNG36' "$tmp/console/cover.png" || { echo 'cover not installed (success)'; exit 1; }

# 7. existing, different cover is kept (success): placeholder message
printf 'OTHER36\n' > "$tmp/console/cover.png"
run_inst 0 cover-kept --original "$tmp/game" --game-dir "$tmp/console"
pin 'Kept existing cover.png in <game-dir>' cover-kept
grep -Fq 'OTHER36' "$tmp/console/cover.png" || { echo 'cover was overwritten (cover-kept)'; exit 1; }

# 8. --game-dir without launch.sh (warning, still succeeds)
mkdir -p "$tmp/badconsole"
run_inst 0 no-launchsh --original "$tmp/game" --game-dir "$tmp/badconsole"
pin 'Warning: no launch.sh in <game-dir>' no-launchsh

# 9. unknown option must not echo offending flag/path back to stdout/stderr
run_inst 0 unknown-opt --mystery-flag=/secret/marker36tok --original "$tmp/game"

# 10. corrupt GOG installer must fail without echoing file path/name
mkdir -p "$fake/bin"
cat > "$fake/bin/innoextract" <<'EOF'
#!/bin/sh
printf 'innoextract error: %s\n' "$*" >&2
exit 1
EOF
chmod +x "$fake/bin/innoextract"
printf 'NOTANINNO36\n' > "$tmp/marker36bad.exe"
PATH="$fake/bin:$PATH" run_inst 1 corrupt-exe --gog-installer "$tmp/marker36bad.exe"

# 11. solo 4:3 launcher contract (--coop off --widescreen off)
run_inst 0 solo-4x3 --original "$tmp/game" --coop off --widescreen off --no-launcher
grep -Fq -- '--game --window' "$h/.local/bin/arcanum-native-port" || { echo 'launcher missing --game --window (solo-4x3)'; exit 1; }
grep -Fq -- '--widescreen="0"' "$h/.local/bin/arcanum-native-port" || { echo 'launcher missing --widescreen="0" (solo-4x3)'; exit 1; }
grep -Fq -- '--no-coop' "$h/.local/bin/arcanum-native-port" || { echo 'launcher missing --no-coop (solo-4x3)'; exit 1; }

# 12. when --game-dir resolves to INSTALL_ROOT, keep existing cover unless --cover-overwrite is set
mkdir -p "$h/share/arcanum-native-port"
printf '#!/bin/sh\n' > "$h/share/arcanum-native-port/launch.sh"
printf 'OTHER_ROOT36\n' > "$h/share/arcanum-native-port/cover.png"
run_inst 0 root-cover-kept --original "$tmp/game" --game-dir "$h/share/arcanum-native-port"
pin 'Kept existing cover.png in <game-dir>' root-cover-kept
grep -Fq 'OTHER_ROOT36' "$h/share/arcanum-native-port/cover.png" || { echo 'install-root cover was overwritten (root-cover-kept)'; exit 1; }

# 13. when --game-dir resolves to INSTALL_ROOT without launch.sh, still install <data-dir>/cover.png
rm -f "$h/share/arcanum-native-port/launch.sh" "$h/share/arcanum-native-port/cover.png"
run_inst 0 root-no-launchsh --original "$tmp/game" --game-dir "$h/share/arcanum-native-port"
pin 'Warning: no launch.sh in <game-dir>' root-no-launchsh
grep -Fq 'PNG36' "$h/share/arcanum-native-port/cover.png" || { echo 'install-root cover missing (root-no-launchsh)'; exit 1; }

echo 'installer-output-contract: OK'
