#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Pull perf/trace output + one-shot device readings back from a Khadas VIM1S after a test run.
# See docs/VIM1S-TESTING.md §2. Collected files are observational only and MUST NOT be committed
# (LEGAL §6); fold the numbers into docs/perf/vim1s-YYYYMMDD.md by hand.
# Read-only on the device: only reads logs/CSVs under $REMOTE_DIR and /sys thermal/GL info.
set -eu

OUT="./collected"
# The literal ~ is intentional: it is expanded by the REMOTE shell over ssh, not
# locally. shellcheck's SC2088 does not apply.
# shellcheck disable=SC2088
REMOTE_DIR="~/arcport"

usage() {
  cat <<EOF
Usage: VIM1S_HOST=<ssh-host> $0 [--out DIR] [--remote-dir DIR]

  VIM1S_HOST     ssh host/alias of the device (required)
  --out DIR      local dir to collect into   (default: ./collected)
  --remote-dir   dir on the device to read   (default: ~/arcport)

Reads only; writes nothing on the device. Do not commit anything it collects.
EOF
}

while [ $# -gt 0 ]; do
  case "$1" in
    --out) shift; OUT="${1:?--out needs a dir}" ;;
    --remote-dir) shift; REMOTE_DIR="${1:?--remote-dir needs a dir}" ;;
    -h|--help) usage; exit 0 ;;
    *) echo "unknown arg: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

HOST="${VIM1S_HOST:-}"
if [ -z "$HOST" ]; then
  echo "error: VIM1S_HOST is not set (ssh host/alias of the device)." >&2
  usage >&2
  exit 2
fi

# Start each collection from an empty dir so files from an earlier run can't be
# mistaken for current measurements.
if [ -e "$OUT" ] && [ -n "$(ls -A "$OUT" 2>/dev/null)" ]; then
  echo "error: output dir '$OUT' is not empty; pass a fresh --out DIR or remove it first." >&2
  exit 2
fi
mkdir -p "$OUT"

if ! command -v rsync >/dev/null 2>&1; then
  echo "error: rsync not found locally; cannot collect run.log/CSVs." >&2
  exit 2
fi

# Pull perf/trace output. Distinguish a genuinely absent remote artifact (fine — a
# run may not have produced it) from a real transfer failure (must be surfaced, not
# swallowed as if nothing was there). rsync 23/24 == some/all files vanished/absent.
pull() {
  # $1 = remote path to fetch, $2 = human label
  if err=$(rsync -avz "$HOST:$1" "$OUT/" 2>&1 1>/dev/null); then
    return 0
  else
    rc=$?
    case "$rc" in
      23|24) echo "note: no $2 on device (nothing transferred)." ;;
      *) echo "error: rsync failed collecting $2 (exit $rc): $err" >&2; return "$rc" ;;
    esac
  fi
}
pull "$REMOTE_DIR/run.log" "run.log" || exit 1
pull "$REMOTE_DIR/"'*.csv' "CSVs" || exit 1

# one-shot device environment: thermals, memory, GPU driver (feeds T5/T6 + B-045)
ssh "$HOST" 'echo "== thermal =="; cat /sys/class/thermal/*/temp 2>/dev/null;
  echo "== free -m =="; free -m;
  echo "== gpu =="; (glxinfo 2>/dev/null | grep -iE "renderer|version|vendor" || es2_info 2>/dev/null | head -40 || echo "no glxinfo/es2_info")' \
  > "$OUT/device-env.txt"

echo "Collected into $OUT/ :"
ls -la "$OUT"
echo "Reminder: observational only — do NOT commit. Record numbers in docs/perf/vim1s-YYYYMMDD.md."
