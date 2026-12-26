#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Arcanum native-port installer (B-005 + B-006, D-009/D-010/D-011/D-027, D-041).
#
# Principle (LEGAL.md §5, D-009): ships NO original game or mod files. It takes
# them from the user's own copy (GOG setup .exe via innoextract, an existing
# install dir, or a CD), verifies every file's sha256 against a manifest in
# manifests/, and COPIES the verified files into a fresh data dir. It never
# modifies the source install.
#
# Exactly three questions are asked (D-010): widescreen, input mode, couch co-op.
# Everything else is always installed. A non-interactive mode (--yes + flags/env)
# pre-answers the three questions for tests and the VIM1S.
#
# Lean (R11): POSIX sh + coreutils only (sha256sum or shasum -a 256). innoextract
# is invoked ONLY when the source is a GOG .exe. No Python/GUI at install time.
#
# Exit codes: 0 ok · 1 file verification failed (missing/wrong hash) · 2 usage/
# config error · 3 missing external dependency.
set -eu

PROG=arcport-install
# Repo root = two levels up from this script (tools/install/).
SELF_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH='' cd -- "$SELF_DIR/../.." && pwd)

# ---- defaults ---------------------------------------------------------------
WIDESCREEN=${ARCPORT_WIDESCREEN:-1}          # 1 = 960x600 16:10 (HighRes), 0 = 800x600 4:3
INPUT=${ARCPORT_INPUT:-}                      # touch|controller|mkb; empty = hw-detected
COOP=${ARCPORT_COOP:-1}                       # 1 = single player, 2 = couch co-op
SOURCE=${ARCPORT_SOURCE:-}                    # GOG .exe, install dir, or CD mount
DATA_DIR=${ARCPORT_DATA_DIR:-}                # fresh prefix to copy into
MANIFEST=${ARCPORT_MANIFEST:-$REPO_ROOT/manifests/gog-1.0.7.4-en.sha256}
UAP=${ARCPORT_UAP:-}                          # user's UAP 2.0.2 installer (official link/copy)
UAP_URL=${ARCPORT_UAP_URL:-}                  # official download URL (allow-listed hosts only)
UAP_MD5=${ARCPORT_UAP_MD5:-5174fcb0950214cd75f6edf733f6c828}  # ModDB md5 (MODS.md); sha256 TBD
ASSUME_YES=${ARCPORT_YES:-0}                  # 1 = non-interactive, accept defaults

# Globals filled by hardware detection.
DETECT_PAD=0
DETECT_TOUCH=0
# Temp dirs to clean on exit. Tracked as separate quoted variables (NOT a single
# whitespace-joined list) so a TMPDIR containing spaces is never word-split into
# unrelated paths by the cleanup trap.
CLEANUP_SRC=""   # innoextract extraction dir
CLEANUP_UAP=""   # UAP download dir
CLEANUP_COVER="" # cover thumbnail download temp file
CLEANUP_COVER_DEST=""
COVER_URL=${ARCPORT_COVER_URL-https://goodoldgames.dev/media/vim1s-cover-arcanum.png}
COVER_SHA256=${ARCPORT_COVER_SHA256-13e202ac7684963f09e332940cd5d15c5be7d9f812df4efb8995850ae8e3b4a9}

# ---- helpers ----------------------------------------------------------------
log()  { printf '%s: %s\n' "$PROG" "$*"; }
warn() { printf '%s: WARNING: %s\n' "$PROG" "$*" >&2; }
die()  { code=$1; shift; printf '%s: ERROR: %s\n' "$PROG" "$*" >&2; exit "$code"; }

cleanup() {
  [ -n "$CLEANUP_SRC" ] && rm -rf -- "$CLEANUP_SRC"
  [ -n "$CLEANUP_UAP" ] && rm -rf -- "$CLEANUP_UAP"
  [ -n "$CLEANUP_COVER" ] && rm -f -- "$CLEANUP_COVER"
  [ -n "$CLEANUP_COVER_DEST" ] && rm -f -- "$CLEANUP_COVER_DEST"
  :
}
# cleanup runs on normal exit; INT/TERM exit with their conventional codes so the
# script does not resume at the point of interruption after cleanup (the EXIT
# trap still fires on the way out).
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

usage() {
  cat <<EOF
$PROG — install the Arcanum native port from the user's own game files.

Usage: $PROG [options]

Source (original files — required; auto-detected if omitted):
  --source PATH      GOG setup .exe (innoextract), install dir, or CD mount
  --data-dir PATH    fresh directory to install into (never the source install)
  --manifest FILE    sha256 manifest to verify against
                     (default: manifests/gog-1.0.7.4-en.sha256)

The three questions (D-010; override to go non-interactive):
  --widescreen 0|1   0 = 800x600 4:3 pillarboxed, 1 = 960x600 16:10 (default 1)
  --input MODE       touch | controller | mkb   (default: hardware-detected)
  --coop 1|2         1 = single player, 2 = couch co-op (default 1)
  --answers K=V,...  widescreen=y|n,input=touch|controller|mkb,coop=1|2
  -y, --yes          accept defaults / detected values, ask nothing

Mods (always installed, LEGAL §5 — official link or your copy, hash-checked):
  --uap FILE         your UAP 2.0.2 installer (ArcanumUnofficialPatchV2.0.2.exe)
  --uap-url URL      official download (terra-arcanum / moddb / nexusmods only)
  --uap-md5 HEX      expected md5 (default ModDB $UAP_MD5)

  -h, --help         this help

Env equivalents: ARCPORT_WIDESCREEN ARCPORT_INPUT ARCPORT_COOP ARCPORT_SOURCE
ARCPORT_DATA_DIR ARCPORT_MANIFEST ARCPORT_UAP ARCPORT_UAP_URL ARCPORT_YES.
EOF
}

# sha256 of a file -> hex on stdout (coreutils sha256sum or BSD/macOS shasum).
sha256_of() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum -- "$1" | cut -d' ' -f1
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 -- "$1" | cut -d' ' -f1
  else
    die 3 "no sha256 tool found (need sha256sum or shasum)"
  fi
}

md5_of() {
  if command -v md5sum >/dev/null 2>&1; then
    md5sum -- "$1" | cut -d' ' -f1
  elif command -v md5 >/dev/null 2>&1; then
    md5 -q -- "$1"
  else
    die 3 "no md5 tool found (need md5sum or md5)"
  fi
}

# ---- argument parsing -------------------------------------------------------
parse_answers() {
  # K=V,K=V,... -> set WIDESCREEN/INPUT/COOP
  IFS=,
  for kv in $1; do
    k=${kv%%=*}; v=${kv#*=}
    case "$k" in
      widescreen) case "$v" in y|yes|1) WIDESCREEN=1 ;; n|no|0) WIDESCREEN=0 ;;
                    *) die 2 "bad widescreen answer: $v" ;; esac ;;
      input)      INPUT=$v ;;
      coop)       case "$v" in y|yes|2|2p) COOP=2 ;; n|no|1|1p) COOP=1 ;;
                    *) die 2 "bad coop answer: $v" ;; esac ;;
      *) die 2 "unknown answer key: $k" ;;
    esac
  done
  unset IFS
}

while [ $# -gt 0 ]; do
  case "$1" in
    --source)     SOURCE=$2; shift 2 ;;
    --source=*)   SOURCE=${1#*=}; shift ;;
    --data-dir)   DATA_DIR=$2; shift 2 ;;
    --data-dir=*) DATA_DIR=${1#*=}; shift ;;
    --manifest)   MANIFEST=$2; shift 2 ;;
    --manifest=*) MANIFEST=${1#*=}; shift ;;
    --widescreen) WIDESCREEN=$2; shift 2 ;;
    --widescreen=*) WIDESCREEN=${1#*=}; shift ;;
    --input)      INPUT=$2; shift 2 ;;
    --input=*)    INPUT=${1#*=}; shift ;;
    --coop)       COOP=$2; shift 2 ;;
    --coop=*)     COOP=${1#*=}; shift ;;
    --answers)    parse_answers "$2"; shift 2 ;;
    --answers=*)  parse_answers "${1#*=}"; shift ;;
    --uap)        UAP=$2; shift 2 ;;
    --uap=*)      UAP=${1#*=}; shift ;;
    --uap-url)    UAP_URL=$2; shift 2 ;;
    --uap-url=*)  UAP_URL=${1#*=}; shift ;;
    --uap-md5)    UAP_MD5=$2; shift 2 ;;
    --uap-md5=*)  UAP_MD5=${1#*=}; shift ;;
    -y|--yes)     ASSUME_YES=1; shift ;;
    -h|--help)    usage; exit 0 ;;
    *) die 2 "unknown option (try --help)" ;;
  esac
done

# Normalise widescreen=y/n too.
case "$WIDESCREEN" in y|yes) WIDESCREEN=1 ;; n|no) WIDESCREEN=0 ;; esac
case "$WIDESCREEN" in 0|1) ;; *) die 2 "widescreen must be 0 or 1 (got '$WIDESCREEN')" ;; esac
case "$COOP" in 1|2) ;; *) die 2 "coop must be 1 or 2 (got '$COOP')" ;; esac
if [ -n "$INPUT" ]; then
  case "$INPUT" in touch|controller|mkb) ;; *) die 2 "input must be touch|controller|mkb (got '$INPUT')" ;; esac
fi

# ---- hardware detection (D-011, lean sysfs probe — see D-041) ---------------
# Fills the input-mode default without SDL/Python at install time. The runtime
# engine still uses SDL2 GameController enumeration (B-007/D-011); this is only
# the installer's default-picker and the user can override it at the prompt.
detect_hardware() {
  for j in /dev/input/js0 /dev/input/js1 /dev/input/js2 /dev/input/js3; do
    [ -e "$j" ] && DETECT_PAD=1
  done
  if [ -r /proc/bus/input/devices ]; then
    if grep -qiE 'Name=.*(gamepad|joystick|game *controller|x-?box|playstation|dualshock|dualsense|wireless controller)' \
         /proc/bus/input/devices; then DETECT_PAD=1; fi
    if grep -qiE 'Name=.*(touch *screen|touchpanel|NVTK)' /proc/bus/input/devices; then DETECT_TOUCH=1; fi
  fi
  return 0
}

default_input_mode() {
  # Table from docs/plan/installer.md: pad (±touch) -> controller; touch only ->
  # touch; neither -> mkb.
  if [ "$DETECT_PAD" = 1 ]; then echo controller
  elif [ "$DETECT_TOUCH" = 1 ]; then echo touch
  else echo mkb; fi
}

coactive_inputs() {
  # Co-active inputs per detection (D-018): controller on a touch device keeps
  # touch active (handheld). Printed as a comma list, empty if none.
  mode=$1
  case "$mode" in
    controller) if [ "$DETECT_TOUCH" = 1 ]; then echo touch; fi ;;
    *) : ;;
  esac
  return 0
}

# ---- interactive prompts (exactly three) ------------------------------------
ask_yes_no() { # $1 prompt  $2 default(1/0) -> echoes 1/0
  _def=$2; _hint=$([ "$_def" = 1 ] && echo "Y/n" || echo "y/N")
  printf '%s [%s] ' "$1" "$_hint" >&2
  read -r _a || _a=""
  case "$_a" in
    [Yy]*) echo 1 ;; [Nn]*) echo 0 ;; "") echo "$_def" ;;
    *) echo "$_def" ;;
  esac
}

prompt_questions() {
  log "Exactly three questions (everything else is installed automatically)."
  # Q1 widescreen
  WIDESCREEN=$(ask_yes_no "1/3  Widescreen? (yes = 960x600 16:10 HighRes, no = 800x600 4:3 pillarboxed)" "$WIDESCREEN")
  # Q2 input mode (default from an explicit --input/env value, else detection)
  _idef=${INPUT:-$(default_input_mode)}
  printf '2/3  Input mode? touch / controller / mkb [%s] ' "$_idef" >&2
  read -r _a || _a=""
  case "$_a" in
    touch|controller|mkb) INPUT=$_a ;;
    "") INPUT=$_idef ;;
    *) warn "unrecognised input '$_a', using detected default '$_idef'"; INPUT=$_idef ;;
  esac
  # Q3 couch co-op
  printf '3/3  Couch co-op? 1 = single player, 2 = two players [%s] ' "$COOP" >&2
  read -r _a || _a=""
  case "$_a" in 1|2) COOP=$_a ;; "") : ;; *) warn "using $COOP" ;; esac
}

# ---- source location + verification (B-006) ---------------------------------
autodetect_source() {
  # D-027: look in common spots; a found path is a required input, not a 4th
  # question. Returns empty if nothing is found.
  # Expand HOME/USER defensively: under set -u an unset var would otherwise abort
  # the whole scan before any candidate (incl. valid ones) is tested.
  for c in \
    "${HOME:-}/Games/GOG/Arcanum" \
    "${HOME:-}/GOG Games/Arcanum" \
    "${HOME:-}/.local/share/Steam/steamapps/common/Arcanum" \
    "/mnt/cdrom" "/media/cdrom" "/run/media/${USER:-}/ARCANUM"
  do
    [ -d "$c" ] && { echo "$c"; return 0; }
  done
  return 1
}

# Sets SRC_ROOT (a global) to the verified-source root. Must NOT run in a command
# substitution: the innoextract branch appends to CLEANUP, and that must reach the
# parent shell so the EXIT trap removes the (large) extraction dir.
resolve_source() {
  case "$SOURCE" in
    *.exe|*.EXE)
      command -v innoextract >/dev/null 2>&1 || \
        die 3 "source is a GOG installer but 'innoextract' is not installed; install it or pass --source with an existing install dir / CD mount"
      _tmp=$(mktemp -d "${TMPDIR:-/tmp}/$PROG.src.XXXXXX")
      CLEANUP_SRC=$_tmp
      log "extracting GOG installer with innoextract ..."
      innoextract -s -d "$_tmp" -- "$SOURCE" >/dev/null 2>&1 || die 1 "innoextract failed to extract <source>"
      # GOG/Inno lays the game under app/.
      if [ -d "$_tmp/app" ]; then SRC_ROOT="$_tmp/app"; else SRC_ROOT="$_tmp"; fi
      ;;
    *)
      [ -d "$SOURCE" ] || die 2 "source directory not found: <source>"
      # Resolve to an absolute physical path (pwd -P) so the "never touch source"
      # guard is reliable even through symlinks.
      SRC_ROOT=$(CDPATH='' cd -- "$SOURCE" && pwd -P)
      ;;
  esac
}

# Count real "<64hex>  path" entries in a manifest (ignores comments/blanks).
manifest_entries() { _c=$(grep -cE '^[0-9a-fA-F]{64}  ' -- "$1" 2>/dev/null) || _c=0; printf '%s' "$_c"; }

# Reject a manifest relpath that could escape the source/data roots (absolute
# path or any ".." component). Called before any path is constructed from it.
check_rel() {
  case "$1" in
    /*|../*|*/../*|*/..|..) die 2 "unsafe manifest path (escapes root)" ;;
  esac
}

verify_source() {
  _root=$1
  [ -f "$MANIFEST" ] || die 2 "manifest not found: <manifest>"
  if [ "$(manifest_entries "$MANIFEST")" -eq 0 ]; then
    die 2 "manifest <manifest> has no file entries — the vanilla GOG 1.0.7.4 EN manifest has not been produced yet (BACKLOG B-052). Pass --manifest with a real manifest to verify against."
  fi
  log "verifying source files against <manifest> ..."
  _missing=0; _wrong=0; _ok=0
  # Read the manifest; sha256sum format is "<hash><2 spaces><relpath>".
  # `|| [ -n "$line" ]` keeps a final line that has no trailing newline.
  while IFS= read -r line || [ -n "$line" ]; do
    case "$line" in ''|\#*) continue ;; esac
    _want=$(printf '%s' "$line" | cut -d' ' -f1)
    _rel=$(printf '%s' "$line" | sed 's/^[0-9a-fA-F]\{64\}  //')
    if [ -z "$_rel" ] || [ "$_rel" = "$line" ]; then continue; fi
    check_rel "$_rel"
    _f="$_root/$_rel"
    if [ ! -f "$_f" ]; then
      printf '  MISSING   %s\n' "$_rel" >&2; _missing=$((_missing+1)); continue
    fi
    _got=$(sha256_of "$_f")
    if [ "$_got" != "$_want" ]; then
      printf '  MISMATCH  %s\n    expected %s\n    got      %s\n' "$_rel" "$_want" "$_got" >&2
      _wrong=$((_wrong+1)); continue
    fi
    _ok=$((_ok+1))
  done < "$MANIFEST"
  if [ "$_missing" -gt 0 ] || [ "$_wrong" -gt 0 ]; then
    die 1 "source verification FAILED: $_missing missing, $_wrong wrong-hash, $_ok ok. Check that --source points at a clean GOG 1.0.7.4 EN copy and matches <manifest>."
  fi
  log "source OK: $_ok files verified against the manifest."
}

# ---- copy into the data dir (never modify the source) -----------------------
guard_data_dir() {
  _root=$1
  [ -n "$DATA_DIR" ] || die 2 "no --data-dir given (the install target; must not be the source install)"
  # Reject any '.'/'..' path component. The physical-prefix containment check
  # below compares strings, so an UNRESOLVED '..' (e.g. --data-dir
  # "$SRC/new/../x" when "$SRC/new" does not exist) would not be recognised as
  # inside the source, yet mkdir -p would later create dirs inside it. Wrapping
  # in slashes lets one glob catch the component at any position.
  case "/$DATA_DIR/" in
    */../*|*/./*) die 2 "data-dir must not contain '.' or '..' path components: <data-dir>" ;;
  esac
  # D-041: install into a FRESH data dir. Refuse an existing path — including a
  # symlink (even dangling) — so an existing/symlinked destination component
  # cannot redirect cp -p or the config write into the source or another file.
  if [ -e "$DATA_DIR" ] || [ -L "$DATA_DIR" ]; then
    die 2 "data-dir already exists: <data-dir> — choose a fresh, nonexistent directory (D-041)"
  fi
  _abs_src=$_root
  # Resolve DATA_DIR to an absolute physical path WITHOUT creating anything yet:
  # creating dirs before the inside-source check below could write into the user's
  # original install (e.g. --data-dir "$SRC/new/sub"). Walk up to the nearest
  # existing ancestor, resolve it with pwd -P (so a symlink into the source is
  # caught), then re-append the not-yet-existing tail. copy_files() mkdir's later.
  _probe=$DATA_DIR; _tail=
  while [ ! -d "$_probe" ]; do
    _tail="/$(basename -- "$_probe")$_tail"
    _probe=$(dirname -- "$_probe")
  done
  _abs_dst=$(CDPATH='' cd -- "$_probe" && pwd -P)$_tail
  case "$_abs_dst/" in
    "$_abs_src"/*) die 2 "refusing to install INTO the source copy (<source>); choose a separate --data-dir" ;;
  esac
  DATA_DIR=$_abs_dst
}

copy_files() {
  _root=$1
  log "copying verified files into <data-dir> (source left untouched) ..."
  mkdir -p -- "$DATA_DIR"
  while IFS= read -r line || [ -n "$line" ]; do
    case "$line" in ''|\#*) continue ;; esac
    _rel=$(printf '%s' "$line" | sed 's/^[0-9a-fA-F]\{64\}  //')
    if [ -z "$_rel" ] || [ "$_rel" = "$line" ]; then continue; fi
    check_rel "$_rel"
    _dst="$DATA_DIR/$_rel"
    mkdir -p -- "$(dirname -- "$_dst")"
    cp -p -- "$_root/$_rel" "$_dst"
  done < "$MANIFEST"
}

# ---- mods: UAP 2.0.2 (+ HighRes 1.5) — LEGAL §5 -----------------------------
# Policy: official link or the user's copy, hash-checked; nothing mirrored by us.
# The NATIVE data-layout application (WeiDU-equivalent) needs SA-20 (spec) and
# B-010 (impl); until then the installer verifies the source and records the mod
# selection in the config, and reports the apply step as pending.
fetch_uap_if_url() {
  [ -n "$UAP_URL" ] || return 0
  # Must be https, then validate the HOST (authority) exactly — a `case` glob like
  # https://*moddb.com/* also matches '/', so it would accept
  # https://evil.example/moddb.com/x. Strip scheme, then path/query/fragment, and
  # reject any userinfo (@) or port (:). Accept only the official domains or their
  # dot-separated subdomains (LEGAL §5).
  case "$UAP_URL" in
    https://*) : ;;
    *) die 2 "refusing non-official UAP URL (LEGAL §5)" ;;
  esac
  _host=${UAP_URL#https://}; _host=${_host%%[/?#]*}
  case "$_host" in
    *@*|*:*) die 2 "refusing UAP URL with userinfo or port (LEGAL §5)" ;;
  esac
  case "$_host" in
    terra-arcanum.com|*.terra-arcanum.com|moddb.com|*.moddb.com|nexusmods.com|*.nexusmods.com) : ;;
    *) die 2 "refusing non-official UAP URL (LEGAL §5)" ;;
  esac
  _dl=$(mktemp -d "${TMPDIR:-/tmp}/$PROG.uap.XXXXXX"); CLEANUP_UAP=$_dl
  _out="$_dl/uap.exe"
  log "downloading UAP from official source ..."
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL -o "$_out" -- "$UAP_URL" || die 1 "UAP download failed (<uap-url>)"
  elif command -v wget >/dev/null 2>&1; then
    wget -qO "$_out" -- "$UAP_URL" || die 1 "UAP download failed (<uap-url>)"
  else
    die 3 "need curl or wget to fetch --uap-url (or pass --uap with your own copy)"
  fi
  UAP=$_out
}

handle_mods() {
  fetch_uap_if_url
  if [ -z "$UAP" ]; then
    warn "no UAP source given (--uap / --uap-url). Mods are required (D-008); the config records uap202+highres15 but the mod data is not present. Re-run with your UAP 2.0.2 copy to complete."
    return 0
  fi
  [ -f "$UAP" ] || die 2 "UAP file not found: <uap-file>"
  _got=$(md5_of "$UAP")
  if [ "$_got" != "$UAP_MD5" ]; then
    die 1 "UAP checksum FAILED (md5 expected $UAP_MD5, got $_got). Use the official ArcanumUnofficialPatchV2.0.2.exe (MODS.md)."
  fi
  log "UAP 2.0.2 verified (md5 $UAP_MD5)."
  warn "native UAP+HighRes data application is not implemented yet (needs SA-20 spec + B-010); this installer verifies and records the mod, it does not yet lay out the mod data."
}

# ---- config (docs/plan/installer.md "Config written") -----------------------
write_config() {
  _res=$([ "$WIDESCREEN" = 1 ] && echo 960x600 || echo 800x600)
  _coop=$([ "$COOP" = 2 ] && echo on || echo off)
  _coact=$(coactive_inputs "$INPUT")
  _cfg="$DATA_DIR/arcport.cfg"
  {
    printf '# Arcanum native port config — generated by %s (do not hand-edit lightly)\n' "$PROG"
    printf 'resolution=%s\n' "$_res"
    printf 'widescreen=%s\n' "$WIDESCREEN"
    printf 'input_mode=%s\n' "$INPUT"
    printf 'input_coactive=%s\n' "$_coact"
    printf 'coop=%s\n' "$_coop"
    printf 'present=fit,linear,60\n'
    printf 'timing=original\n'
    printf 'mods=uap202+highres15\n'
    printf 'xp_per_hit=off\n'
    printf 'master_educator=off\n'
    printf 'renderer=gles2\n'
    printf 'art_cache_mb=96\n'
    printf 'data_dir=%s\n' "$DATA_DIR"
  } > "$_cfg"
  log "wrote <config-file>"
}

# ---- main -------------------------------------------------------------------
log "arcport installer - unofficial fan project. Not affiliated with or"
log "endorsed by Troika Games, Sierra, Activision or GOG (LEGAL.md §8)."
detect_hardware

# Resolve the three answers: interactive unless --yes / a non-tty / env/flags.
if [ "$ASSUME_YES" = 1 ]; then
  [ -n "$INPUT" ] || INPUT=$(default_input_mode)
elif [ -t 0 ]; then
  prompt_questions
else
  # No tty and no --yes: run non-interactively with defaults (CI/VIM1S).
  [ -n "$INPUT" ] || INPUT=$(default_input_mode)
fi

# Source is required; auto-detect if not supplied (D-027).
if [ -z "$SOURCE" ]; then
  SOURCE=$(autodetect_source || true)
  [ -n "$SOURCE" ] || die 2 "could not locate the original game files; pass --source (GOG setup .exe, install dir, or CD mount)"
  log "auto-detected source: <source>"
fi

# Sets SRC_ROOT directly (NOT via $(...)) so CLEANUP survives into the EXIT trap.
SRC_ROOT=
resolve_source
verify_source "$SRC_ROOT"
guard_data_dir "$SRC_ROOT"
# Validate/download the mods (handle_mods) BEFORE copying anything. A missing UAP
# file, a wrong checksum, or a failed download must abort while the destination is
# still untouched — copy_files is the first step that creates DATA_DIR, so leaving
# it last means a mod failure cannot leave a populated dir that the D-041 fresh-dir
# guard would then reject on retry.
handle_mods
install_cover() {
  _src=""
  _tmp=""
  if [ -n "$COVER_URL" ]; then
    _tmp=$(mktemp "${TMPDIR:-/tmp}/$PROG.cover.XXXXXX" 2>/dev/null || true)
  fi
  if [ -n "$_tmp" ]; then
    CLEANUP_COVER=$_tmp
    if command -v curl >/dev/null 2>&1; then
      curl -fsSL --max-time 10 --max-filesize 524288 -- "$COVER_URL" 2>/dev/null | head -c 524289 > "$_tmp" || true
    elif command -v wget >/dev/null 2>&1 && command -v timeout >/dev/null 2>&1; then
      timeout 10 wget -q -T 10 -O - -- "$COVER_URL" 2>/dev/null | head -c 524289 > "$_tmp" || true
    fi
    if [ -s "$_tmp" ]; then
      _cov_sz=$(wc -c 2>/dev/null < "$_tmp" | tr -d ' \t\n\r' || echo 0)
      _cov_sig=$(od -An -tx1 -N 24 "$_tmp" 2>/dev/null | tr -d ' \t\n\r')
      _cov_end=$(tail -c 12 "$_tmp" 2>/dev/null | od -An -tx1 2>/dev/null | tr -d ' \t\n\r')
      _cov_sha=""
      if command -v sha256sum >/dev/null 2>&1; then
        _cov_sha=$(sha256sum < "$_tmp" 2>/dev/null) || _cov_sha=""
      elif command -v shasum >/dev/null 2>&1; then
        _cov_sha=$(shasum -a 256 < "$_tmp" 2>/dev/null) || _cov_sha=""
      fi
      _cov_sha=${_cov_sha%% *}
      if [ "${_cov_sz:-0}" -gt 64 ] &&
         [ "${_cov_sz:-0}" -le 524288 ] &&
         [ "$_cov_sig" = "89504e470d0a1a0a0000000d4948445200000140000000a0" ] &&
         [ "$_cov_end" = "0000000049454e44ae426082" ] &&
         [ -n "$COVER_SHA256" ] && [ "$_cov_sha" = "$COVER_SHA256" ]; then
        chmod 0644 "$_tmp" 2>/dev/null || true
        _src=$_tmp
      fi
    fi
  fi
  if [ -z "$_src" ] && [ -f "$REPO_ROOT/packaging/vim1s/cover.png" ]; then
    _src="$REPO_ROOT/packaging/vim1s/cover.png"
  fi
  if [ -n "$_src" ] && [ -f "$_src" ] && [ ! -e "$DATA_DIR/cover.png" ] && [ ! -L "$DATA_DIR/cover.png" ]; then
    _cov_ok=0
    _dest_tmp=$(mktemp "$DATA_DIR/.cover.XXXXXX" 2>/dev/null || true)
    if [ -n "$_dest_tmp" ]; then
      CLEANUP_COVER_DEST=$_dest_tmp
      if cp -f "$_src" "$_dest_tmp" 2>/dev/null && { chmod 0644 "$_dest_tmp" 2>/dev/null || true; }; then
        _placed=0
        if ln -T "$_dest_tmp" "$DATA_DIR/cover.png" 2>/dev/null; then
          _placed=1
        elif [ ! -L "$DATA_DIR/cover.png" ] && [ ! -e "$DATA_DIR/cover.png" ] &&
             mv -nT "$_dest_tmp" "$DATA_DIR/cover.png" 2>/dev/null &&
             [ ! -e "$_dest_tmp" ]; then
          _placed=1
        fi
        rm -f -- "$_dest_tmp"
        CLEANUP_COVER_DEST=""
        if [ "$_placed" -eq 1 ]; then
          _cov_ok=1
          log "installed console cover: <data-dir>/cover.png"
        fi
      else
        rm -f -- "$_dest_tmp"
        CLEANUP_COVER_DEST=""
      fi
    fi
    if [ "$_cov_ok" -eq 0 ] && [ ! -e "$DATA_DIR/cover.png" ] && [ ! -L "$DATA_DIR/cover.png" ]; then
      warn "failed to install console cover: <data-dir>/cover.png"
    fi
  fi
  if [ -n "$CLEANUP_COVER" ]; then
    rm -f -- "$CLEANUP_COVER"
    CLEANUP_COVER=""
  fi
}

copy_files "$SRC_ROOT"
write_config
install_cover

log "done. widescreen=$WIDESCREEN input=$INPUT coop=$COOP data_dir=<data-dir>"
