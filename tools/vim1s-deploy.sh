#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Deploy the ARM64 engine + the user's own game data to a Khadas VIM1S for testing.
# See docs/VIM1S-TESTING.md. Hard rules it must honour:
#   - never touches any pre-existing/original install: writes ONLY under $REMOTE_DIR (~/arcport).
#   - game data is the user's own copy, read on our side, hash-checked on device; never committed.
# Dry-run by default (prints the rsync commands). Pass --go to actually transfer.
set -eu

usage() {
  cat <<EOF
Usage: VIM1S_HOST=<ssh-host> $0 [--go] [--bin PATH] [--data DIR] [--remote-dir DIR]

  VIM1S_HOST     ssh host/alias of the device (required; e.g. 'vim1s' from ~/.ssh/config)
  --go           actually rsync (default: dry-run, nothing is transferred)
  --bin PATH     engine binary to deploy        (default: ./arcport-arm64)
  --data DIR     user-provided game data dir    (default: \$ARCPORT_DATA, else skip)
  --remote-dir   target dir on the device       (default: ~/arcport)

Deploys to \$REMOTE_DIR only. Never writes outside it; never modifies an original install.
EOF
}

GO=0
BIN="./arcport-arm64"
DATA="${ARCPORT_DATA:-}"
# The literal ~ is intentional: it is expanded by the REMOTE shell over ssh, not
# locally (see the allow-list note below). shellcheck's SC2088 does not apply.
# shellcheck disable=SC2088
REMOTE_DIR="~/arcport"

while [ $# -gt 0 ]; do
  case "$1" in
    --go) GO=1 ;;
    --bin) shift; BIN="${1:?--bin needs a path}" ;;
    --data) shift; DATA="${1:?--data needs a dir}" ;;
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

# Reject anything that could escape the scratch dir or word-split on the remote
# shell. Spaces/metachars are refused (not quoted) so the unquoted `~` below still
# expands on the device; a scratch dir never needs them.
case "$REMOTE_DIR" in
  *..*)
    echo "refusing: --remote-dir '$REMOTE_DIR' contains '..' (path traversal)." >&2
    exit 2 ;;
  *[!A-Za-z0-9._/~-]*)
    echo "refusing: --remote-dir '$REMOTE_DIR' has unsafe characters (spaces/shell metachars)." >&2
    exit 2 ;;
esac
# Allow-list: only ~/arcport (and paths strictly under it). This rejects siblings
# like ~/original-install and ~/arcport-evil, so original installs stay untouched.
# shellcheck disable=SC2088  # literal ~ patterns match the remote path (see note above)
case "$REMOTE_DIR" in
  "~/arcport"|"~/arcport/"*|/home/*/arcport|/home/*/arcport/*|/root/arcport|/root/arcport/*) : ;;
  *)
    echo "refusing: --remote-dir '$REMOTE_DIR' is not the ~/arcport scratch dir." >&2
    echo "deploy only ever writes under ~/arcport (original installs stay untouched)." >&2
    exit 2 ;;
esac

if [ ! -e "$BIN" ]; then
  echo "error: binary '$BIN' not found (build it per docs/VIM1S-TESTING.md §1)." >&2
  exit 2
fi

run() {
  # shellcheck disable=SC2145
  if [ "$GO" -eq 1 ]; then
    echo "+ $@"
    "$@"
  else
    echo "DRY-RUN: $@"
  fi
}

echo "Target: $HOST:$REMOTE_DIR   (mode: $( [ "$GO" -eq 1 ] && echo GO || echo DRY-RUN ))"

run ssh "$HOST" "mkdir -p $REMOTE_DIR"
run rsync -avz "$BIN" "$HOST:$REMOTE_DIR/arcport"

if [ -n "$DATA" ]; then
  if [ ! -d "$DATA" ]; then
    echo "error: --data dir '$DATA' not found." >&2
    exit 2
  fi
  # trailing slash: copy contents into $REMOTE_DIR/data/. Read-only on our side; hash-checked on device.
  run rsync -avz --chmod=Du+rwx,go-w "$DATA/" "$HOST:$REMOTE_DIR/data/"
else
  echo "note: no game data dir given (--data or \$ARCPORT_DATA); binary only."
fi

if [ "$GO" -eq 0 ]; then
  echo "Dry-run only. Re-run with --go to transfer."
fi
