#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Site release packaging for goodoldgames.dev & GitHub Releases (arcport).
# Produces under --out DIR (default build-release/, gitignored):
#   arcanum-native-port-<ver>-linux-<arch>.tar.gz   (clean-room port archive)
#   arcanum-native-port-<ver>-linux-<arch>.run      (self-extracting GUI setup)
#   arcanum-setup-wizard-linux-<arch>               (standalone online GUI wizard)
#   SHA256SUMS-<arch>
#
# Layout of arcanum-native-port-<ver>-linux-<arch>/ (exact allowlist, 11 files):
#   LICENSE LICENSE-docs README.md LEGAL.md THIRD_PARTY.md VERSION install
#   setup-gui cover.png bin/arcport bin/arcanum-setup-gui
#
# NO original game data is ever packed (LEGAL.md §5).
#
# Usage: tools/make-release.sh --version VER [--setup-gui BIN]
#                              [--arch x86_64|aarch64] [--engine BIN]
#                              [--out DIR] [--no-run]
set -eu
root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd -P)
ver='' arch='' engine='' gui='' out=build-release no_run=0
while [ $# -gt 0 ]; do
    case $1 in
        --version) ver=$2; shift 2;;
        --arch) arch=$2; shift 2;;
        --engine) engine=$2; shift 2;;
        --setup-gui) gui=$2; shift 2;;
        --out) out=$2; shift 2;;
        --no-run) no_run=1; shift;;
        -h|--help) sed -n '3,19p' "$0"; exit 0;;
        *) echo "make-release: unknown argument: $1" >&2; exit 2;;
    esac
done
if [ -z "$ver" ]; then
    echo "make-release: --version is required" >&2
    exit 2
fi

host=$(uname -m); case $host in amd64) host=x86_64;; arm64) host=aarch64;; esac
[ -n "$arch" ] || arch=$host
case $arch in x86_64|aarch64) ;; *) echo "make-release: unsupported arch $arch" >&2; exit 2;; esac

src_ver=$(sed -n 's/.*return "\([0-9][0-9.]*\)".*/\1/p' "$root/src/core/version.c" | head -n 1)
[ "$src_ver" = "$ver" ] || { echo "make-release: src/core/version.c is '$src_ver', not '$ver'" >&2; exit 1; }

if [ -z "${SOURCE_DATE_EPOCH:-}" ]; then
    SOURCE_DATE_EPOCH=$(cd "$root" && git log -1 --format=%ct 2>/dev/null || echo 0)
fi
export SOURCE_DATE_EPOCH
mkdir -p "$out"; out=$(CDPATH='' cd -- "$out" && pwd -P)

# --- engine & setup-gui -------------------------------------------------------
if [ -z "$engine" ]; then
    [ "$arch" = "$host" ] || { echo "make-release: building $arch needs an $arch host (or pass --engine)" >&2; exit 1; }
    bdir="$out/build-$arch"
    repro="-ffile-prefix-map=$root=. -ffile-prefix-map=$bdir=."
    cmake -S "$root" -B "$bdir" -DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_C_FLAGS="$repro" >/dev/null
    cmake --build "$bdir" --target arcport
    engine="$bdir/arcport"
fi
if [ -z "$gui" ]; then
    [ "$arch" = "$host" ] || { echo "make-release: building $arch setup-gui needs an $arch host (or pass --setup-gui)" >&2; exit 1; }
    mkdir -p "$out/build-$arch"
    gui="$out/build-$arch/arcanum-setup-gui"
    # shellcheck disable=SC2046
    "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic \
        "-ffile-prefix-map=$root=." "-ffile-prefix-map=$out/build-$arch=." \
        -DARCANUM_SETUP_VERSION="\"$ver\"" \
        "$root/packaging/linux/arcanum_online_setup_gui.c" \
        $(pkg-config --cflags --libs sdl2) -lpthread -o "$gui"
fi
grep -q "arcport v$ver" "$gui" || { echo "make-release: $gui does not say 'arcport v$ver'" >&2; exit 1; }
arch_pat="x86-64"
[ "$arch" = aarch64 ] && arch_pat="aarch64"
file -b "$engine" | grep -q "$arch_pat" || { echo "make-release: $engine is not an $arch ELF" >&2; exit 1; }
file -b "$gui" | grep -q "$arch_pat" || { echo "make-release: $gui is not an $arch ELF" >&2; exit 1; }

# --- stage --------------------------------------------------------------------
pkg="arcanum-native-port-$ver-linux-$arch"
stage="$out/stage-$arch"; rm -rf "$stage"; mkdir -p "$stage/$pkg/bin"
p="$stage/$pkg"
for d in LICENSE LICENSE-docs LICENSES.md README.md LEGAL.md THIRD_PARTY.md; do install -m 644 "$root/$d" "$p/$d"; done
printf '%s linux-%s\n' "$ver" "$arch" > "$p/VERSION"; chmod 644 "$p/VERSION"
install -m 755 "$root/packaging/linux/install" "$p/install"
install -m 755 "$root/packaging/linux/setup-gui" "$p/setup-gui"
install -m 644 "$root/packaging/vim1s/cover.png" "$p/cover.png"

strip_tool="strip"
if [ "$arch" != "$host" ]; then
    if [ "$arch" = aarch64 ] && command -v aarch64-linux-gnu-strip >/dev/null 2>&1; then
        strip_tool="aarch64-linux-gnu-strip"
    elif command -v llvm-strip >/dev/null 2>&1; then
        strip_tool="llvm-strip"
    else
        strip_tool=":"
    fi
fi
install -m 755 "$engine" "$p/bin/arcport"; $strip_tool "$p/bin/arcport"
install -m 755 "$gui" "$p/bin/arcanum-setup-gui"; $strip_tool "$p/bin/arcanum-setup-gui"
wiz="$out/arcanum-setup-wizard-linux-$arch"
install -m 755 "$p/bin/arcanum-setup-gui" "$wiz"
cmp -s "$root/packaging/vim1s/cover.png" "$p/cover.png" || { echo "make-release: cover.png changed while staging" >&2; exit 1; }

# --- deterministic archive ----------------------------------------------------
tb="$out/$pkg.tar.gz"
( cd "$stage" && find "$pkg" -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} + && \
  tar --sort=name --format=gnu --owner=0 --group=0 --numeric-owner --mtime="@$SOURCE_DATE_EPOCH" -cf - "$pkg" ) \
  | gzip -9n > "$tb"

# --- audit: exact allowlist + LEGAL.md §5 markers (no game data) --------------
allow="LICENSE LICENSE-docs LICENSES.md README.md LEGAL.md THIRD_PARTY.md VERSION install setup-gui cover.png bin/arcport bin/arcanum-setup-gui"
dirs="bin"
bad=''
for m in $(tar tzf "$tb"); do
    case $m in "$pkg/") continue;; "$pkg/"*) r=${m#"$pkg"/};; *) bad="$bad outside:$m"; continue;; esac
    r=${r%/}
    ok=0; for a in $allow $dirs; do [ "$a" = "$r" ] && ok=1; done
    [ $ok = 1 ] || bad="$bad not-allowed:$r"
    if printf '%s\n' "$r" | grep -Eiq '\.(exe|dll|dat|patch[0-9]|art|bik|mp3|wav|mes|sec|pro|mob|dlg|scr|tfaf|tfai|gsi|snap|gzf|rar|zip|gog|7z|tgz)$|(^|/)(gamedata|rea)/'; then
        bad="$bad forbidden:$r"
    fi
done
n=$(tar tzf "$tb" | grep -vc '/$'); [ "$n" -eq 12 ] || bad="$bad file-count:$n"
[ -z "$bad" ] || { echo "make-release: AUDIT FAILED for $tb:$bad" >&2; exit 1; }
tar xzOf "$tb" "$pkg/cover.png" | cmp -s - "$root/packaging/vim1s/cover.png" || { echo "make-release: cover.png in archive differs" >&2; exit 1; }

sums="$out/SHA256SUMS-$arch"
( cd "$out" && sha256sum "$pkg.tar.gz" "arcanum-setup-wizard-linux-$arch" ) > "$sums"
if [ "$no_run" -eq 0 ]; then
    sh "$root/tools/make-run.sh" "$tb" "$out/$pkg.run"
    ( cd "$out" && sha256sum "$pkg.run" ) >> "$sums"
fi
cat "$sums"
