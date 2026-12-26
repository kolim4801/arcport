#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Regression test for tools/size-gate.sh (B-047): a forbidden NEEDED dep must
# fail through BOTH readers (readelf, objdump), a clean binary must pass, and
# an unreadable input must fail rather than silently pass.
# Usage: size-gate-test.sh <repo-root> <c-compiler>
set -eu
root=${1:?root}; cc=${2:-cc}
gate="$root/tools/size-gate.sh"
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
printf 'int forbidden_fn(void){return 1;}\n' > "$d/f.c"
printf 'int forbidden_fn(void);\nint main(void){return forbidden_fn()-1;}\n' > "$d/bad.c"
printf 'int main(void){return 0;}\n' > "$d/ok.c"
"$cc" -shared -fPIC -o "$d/libavcodec.so" "$d/f.c"
"$cc" -o "$d/bad" "$d/bad.c" -L"$d" -lavcodec -Wl,--no-as-needed
"$cc" -o "$d/ok" "$d/ok.c"
printf 'not an elf\n' > "$d/junk"

fail=0; ran=0
for r in readelf objdump; do
  if ! command -v "$r" >/dev/null 2>&1; then echo "skip reader $r (absent)"; continue; fi
  ran=$((ran + 1))
  if SIZE_GATE_READER=$r sh "$gate" "$d/bad" >"$d/out" 2>&1; then
    echo "FAIL[$r]: forbidden dep passed"; cat "$d/out"; fail=1
  elif ! grep -q 'FORBID  libavcodec.so' "$d/out"; then
    echo "FAIL[$r]: forbidden dep not reported"; cat "$d/out"; fail=1
  fi
  if ! SIZE_GATE_READER=$r sh "$gate" "$d/ok" >"$d/out" 2>&1; then
    echo "FAIL[$r]: clean binary failed"; cat "$d/out"; fail=1
  elif ! grep -q 'ok      libc.so' "$d/out"; then
    echo "FAIL[$r]: libc NEEDED not parsed"; cat "$d/out"; fail=1
  fi
  if SIZE_GATE_READER=$r sh "$gate" "$d/junk" >"$d/out" 2>&1; then
    echo "FAIL[$r]: unreadable input passed"; cat "$d/out"; fail=1
  fi
  # Reader failure on a valid ELF (strip succeeds): a failing $r shim first on
  # PATH must make the gate fail, not pass with an empty NEEDED list.
  mkdir -p "$d/shim"
  printf '#!/bin/sh\nexit 1\n' > "$d/shim/$r"
  chmod +x "$d/shim/$r"
  if PATH="$d/shim:$PATH" SIZE_GATE_READER=$r sh "$gate" "$d/ok" >"$d/out" 2>&1; then
    echo "FAIL[$r]: reader failure passed"; cat "$d/out"; fail=1
  elif ! grep -q 'could not read' "$d/out"; then
    echo "FAIL[$r]: reader failure not reported"; cat "$d/out"; fail=1
  fi
  rm -f "$d/shim/$r"
done
if [ "$ran" -eq 0 ]; then echo "FAIL: neither readelf nor objdump available"; fail=1; fi
# Invalid size target must fail, not silently pass (CR #17).
for z in 0 000; do
  if SIZE_TARGET_BYTES=$z sh "$gate" "$d/ok" >"$d/out" 2>&1; then
    echo "FAIL: zero SIZE_TARGET_BYTES=$z passed"; fail=1
  fi
done
if SIZE_TARGET_BYTES=abc sh "$gate" "$d/ok" >"$d/out" 2>&1; then
  echo "FAIL: invalid SIZE_TARGET_BYTES passed"; fail=1
fi
# Allow-list must match the full SONAME (no trailing components).
printf 'int g(void){return 0;}\n' > "$d/g.c"
"$cc" -shared -fPIC -o "$d/libz.so.1.avcodec" "$d/g.c" -Wl,-soname,libz.so.1.avcodec
printf 'int g(void);\nint main(void){return g();}\n' > "$d/sneak.c"
"$cc" -o "$d/sneak" "$d/sneak.c" "$d/libz.so.1.avcodec" -Wl,--no-as-needed
if sh "$gate" "$d/sneak" >"$d/out" 2>&1; then
  echo "FAIL: libz.so.1.avcodec passed the allow-list"; cat "$d/out"; fail=1
fi
[ "$fail" -eq 0 ] && echo "size-gate-test: OK"
exit "$fail"
