#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Fails if tracked files include game data, binaries or decompiler output (LEGAL.md §5).
set -eu
bad=$(git ls-files | grep -iE '\.(exe|dll|dat|patch[0-9]|art|bik|mp3|wav|mes|sec|pro|mob|dlg|scr|tfaf|tfai|gsi|snap|gzf|zip|rar|7z|tgz)$|(^|/)gamedata/|(^|/)rea/' || true)
big=$(git ls-files -z | xargs -0 -r du -k 2>/dev/null | awk '$1>1024{print $2}')
dec=$(git ls-files -z | grep -zvE '(\.md|^tools/check-clean\.sh)$' | xargs -0 -r grep -lIE '\bFUN_[0-9a-fA-F]{6,}|\bDAT_00[0-9a-fA-F]+|\bundefined[1248]\b|__thiscall' 2>/dev/null || true)
cm=$(git ls-files -z | grep -zvE '^(third_party/|tools/check-clean\.sh$)' | xargs -0 -r grep -lIE '^(<<<<<<<|>>>>>>>)( |$)' 2>/dev/null || true)
if [ -n "$cm" ]; then echo "check-clean: unresolved merge-conflict markers in:"; echo "$cm"; exit 1; fi
# ARC-36 (LEGAL §6b): installer messages must not print user paths. Static
# leg — the runtime leg is tests/installer-output-contract.sh (CTest
# installer_output_contract + dedicated ci-local run).
# shellcheck disable=SC2016  # literal $ intended: pattern matches the shell source text
ins=$(grep -nE 'printf .*\$(GOG_EXE|ORIG_DIR|UAP_EXE|FINAL_DATA_DIR|DATA_TARGET|GAME_DIR|BIN_DIR)' packaging/linux/install 2>/dev/null || true)
if [ -n "$ins" ]; then echo "check-clean: installer prints user paths (LEGAL §6b):"; echo "$ins"; exit 1; fi
if [ -n "$bad$big$dec" ]; then echo "check-clean: forbidden, oversized or decompiler-derived files:"; echo "$bad"; echo "$big"; echo "$dec"; exit 1; fi
echo "check-clean: OK"
