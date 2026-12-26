#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# ctest 'oracle' (B-030): exercise the oracle capture SCHEMA + COMPARE path with
# no game, no X and no ffmpeg — using the dry-run synthetic capture.
#
# Checks:
#   1. Dry-run capture produces the exact schema header for every scenario and
#      only well-formed integer rows.
#   2. parity-compare --trace accepts the schema: identical PASS, within
#      wall-tolerance PASS, beyond wall-tolerance FAIL(rc1).
#   3. oracle-metrics compare: identical PASS, a slow engine FAIL(rc1).
#
# Env (set by CMake): PARITY = parity-compare binary, ORACLE_DIR = tools/oracle.
set -eu

PARITY="${PARITY:?PARITY (parity-compare path) must be set}"
ORACLE_DIR="${ORACLE_DIR:?ORACLE_DIR (tools/oracle path) must be set}"
CAPTURE="$ORACLE_DIR/oracle-capture.sh"
SYNTH="$ORACLE_DIR/oracle-synth.sh"
METRICS="$ORACLE_DIR/oracle-metrics.sh"

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT INT TERM
fail() { echo "FAIL: $*" >&2; exit 1; }

HDR="idx,event,value,wall_ms"
REPO=$(CDPATH='' cd -- "$ORACLE_DIR/../.." && pwd -P)

# expect_rc EXPECTED MSG -- CMD... : run CMD, assert its exit code.
expect_rc() {
  _want="$1"; _msg="$2"; shift 2
  [ "$1" = "--" ] && shift
  if "$@" >/dev/null 2>&1; then _got=0; else _got=$?; fi
  [ "$_got" = "$_want" ] || fail "$_msg (wanted rc$_want, got rc$_got)"
}

# --- 1. schema of every scenario's dry-run output ---------------------------
for scn in menu-idle scroll-test anim-loop; do
  sh "$CAPTURE" --scenario "$scn" --dry-run --out "$WORK/$scn" >/dev/null 2>&1 \
    || fail "dry-run capture failed for $scn"
  csv="$WORK/$scn/$scn.csv"
  [ -f "$csv" ] || fail "no CSV produced for $scn"
  got=$(head -n 1 "$csv")
  [ "$got" = "$HDR" ] || fail "$scn header '$got' != '$HDR'"
  # Every data row must be int,token,int,int (no floats, no empty fields, LF).
  awk -F, 'NR==1{next}
    { if (NF!=4) { print "nf="NF" @ "NR; bad=1; exit }
      if ($1 !~ /^[0-9]+$/ || $3 !~ /^-?[0-9]+$/ || $4 !~ /^[0-9]+$/) { print "nonint @ "NR; bad=1; exit }
      if ($2 !~ /^(present|scroll|anim)$/) { print "badevent @ "NR; bad=1; exit } }
    END{ exit bad }' "$csv" || fail "$scn has malformed rows"
  rows=$(awk 'END{print NR-1}' "$csv")
  [ "$rows" -gt 0 ] || fail "$scn produced no data rows"
  echo "ok: schema $scn ($rows rows)"
done

# --- 2. parity-compare --trace on the schema --------------------------------
sh "$SYNTH" --metric frame --duration-ms 4000 --out "$WORK/o.csv"
cp "$WORK/o.csv" "$WORK/e.csv"
awk -F, 'NR==1{print;next}{printf "%s,%s,%s,%d\n",$1,$2,$3,$4+8}'  "$WORK/o.csv" > "$WORK/within.csv"
awk -F, 'NR==1{print;next}{printf "%s,%s,%s,%d\n",$1,$2,$3,$4+40}' "$WORK/o.csv" > "$WORK/beyond.csv"

"$PARITY" --trace "$WORK/o.csv" "$WORK/e.csv"     >/dev/null || fail "identical trace should PASS"
echo "ok: parity-compare identical PASS"
"$PARITY" --trace "$WORK/o.csv" "$WORK/within.csv" >/dev/null || fail "within-tol trace should PASS"
echo "ok: parity-compare within-tol PASS"
if "$PARITY" --trace "$WORK/o.csv" "$WORK/beyond.csv" >/dev/null; then
  fail "beyond-tol trace should FAIL (rc1)"
else
  rc=$?; [ "$rc" = 1 ] || fail "beyond-tol expected rc1, got $rc"
fi
echo "ok: parity-compare beyond-tol FAIL(rc1)"

# --- 3. oracle-metrics compare ----------------------------------------------
sh "$METRICS" compare "$WORK/o.csv" "$WORK/e.csv" >/dev/null || fail "identical metrics should PASS"
echo "ok: oracle-metrics identical PASS"
awk -F, 'NR==1{print;next}{printf "%s,%s,%s,%d\n",$1,$2,$3,int($4*1.2)}' "$WORK/o.csv" > "$WORK/slow.csv"
if sh "$METRICS" compare "$WORK/o.csv" "$WORK/slow.csv" >/dev/null; then
  fail "slow engine metrics should FAIL (rc1)"
else
  rc=$?; [ "$rc" = 1 ] || fail "slow metrics expected rc1, got $rc"
fi
echo "ok: oracle-metrics slow-engine FAIL(rc1)"

# --- 4. repo-containment guard: traversal + symlink (finding 1) -------------
# A positive --out OUTSIDE the repo must be accepted.
sh "$CAPTURE" --scenario menu-idle --dry-run --out "$WORK/ok-out" >/dev/null 2>&1 \
  || fail "dry-run with an external --out should be accepted"
echo "ok: external --out accepted"

# A '../' path that RESOLVES inside the repo must be refused (rc2), even though
# the literal string is not a prefix of the repo root.
expect_rc 2 "'../' --out resolving into the repo must be refused" -- \
  sh "$CAPTURE" --scenario menu-idle --dry-run --out "$ORACLE_DIR/../../captures-xyz"
[ -e "$REPO/captures-xyz" ] && fail "guard let a traversal --out create a dir in the repo"
echo "ok: traversal --out refused"

# A SYMLINK outside the repo that points INTO the repo must be refused.
ln -s "$REPO" "$WORK/repo-link"
expect_rc 2 "symlinked --out pointing into the repo must be refused" -- \
  sh "$CAPTURE" --scenario menu-idle --dry-run --out "$WORK/repo-link/captures-sym"
[ -e "$REPO/captures-sym" ] && fail "guard let a symlinked --out create a dir in the repo"
echo "ok: symlinked --out refused"

# A NONEXISTENT component followed by '..' must not smuggle --out back into the
# repo (codex r2 finding 1): $WORK/nx/../../..<REPO>/captures-nx.
workp=$(CDPATH='' cd -- "$WORK" && pwd -P)   # physical: macOS /var -> /private/var
nx="$workp/does-not-exist"
up=$(printf '%s' "$workp" | awk -F/ '{s=""; for(i=2;i<=NF;i++) s=s"../"; print s}')
expect_rc 2 "missing-component '..' --out resolving into the repo must be refused" -- \
  sh "$CAPTURE" --scenario menu-idle --dry-run --out "$nx/../$up${REPO#/}/captures-nx"
[ -e "$REPO/captures-nx" ] && fail "guard let a missing-component traversal create a dir in the repo"
echo "ok: missing-component traversal --out refused"

# Scenario / checkpoint names are filename components only (codex r3): a
# name=../... or checkpoint ../... must not escape --out.
printf 'name=../captures-name\nmetric=frame\nduration_ms=500\n' > "$WORK/evil-name.scn"
expect_rc 2 "scenario name= with '..' must be refused" -- \
  sh "$CAPTURE" --scenario "$WORK/evil-name.scn" --dry-run --out "$WORK/evil-out"
printf 'metric=frame\nduration_ms=500\ncheckpoint ../../cp-evil\n' > "$WORK/evil-cp.scn"
expect_rc 2 "checkpoint name with '..' must be refused" -- \
  sh "$CAPTURE" --scenario "$WORK/evil-cp.scn" --dry-run --out "$WORK/evil-out2"
[ -e "$WORK/captures-name.csv" ] && fail "name= traversal wrote outside --out"
echo "ok: traversal scenario/checkpoint names refused"

# Real producers that cannot measure yet must fail loudly (not write zeros).
for scn in scroll-test anim-loop; do
  out=$(sh "$CAPTURE" --scenario "$scn" --out "$WORK/real-$scn" 2>&1) && fail "real $scn should be unsupported"
  case "$out" in *"unsupported until B-055"*) : ;; *) fail "real $scn: no loud B-055 error: $out" ;; esac
done
out=$(sh "$CAPTURE" --scenario menu-idle --out "$WORK/real-menu" 2>&1) && fail "real menu-idle (x11grab-change) should be unsupported"
case "$out" in *"unsupported until B-055"*) : ;; *) fail "menu-idle: no loud B-055 error: $out" ;; esac
out=$(sh "$CAPTURE" --scenario menu-idle --ts-method winedbg-fps --out "$WORK/real-wd" 2>&1) && fail "winedbg-fps should be unsupported"
case "$out" in *"unsupported until B-055"*) : ;; *) fail "winedbg-fps: no loud B-055 error: $out" ;; esac
echo "ok: unsupported real producers fail loudly"

# A failed frame extraction must FAIL the capture, not leave a header-only CSV
# reported as success (codex r4). Stub wine/xdotool/ffmpeg on PATH: the grab
# "records", the extraction decode exits 1.
stub="$WORK/stub"; mkdir -p "$stub"
printf '#!/bin/sh\nexec sleep 1\n' > "$stub/wine"
printf '#!/bin/sh\nexit 0\n' > "$stub/xdotool"
cat > "$stub/ffmpeg" <<'STUB'
#!/bin/sh
case "$*" in *mpdecimate*) echo "stub decode error" >&2; exit 1 ;; *) exec sleep 1 ;; esac
STUB
# Portable sub-second clock stub so this also runs where date is BSD (macOS):
cat > "$stub/date" <<'STUB'
#!/bin/sh
case "$1" in +%N) echo 000000000 ;; +%s.%N) echo "$(/bin/date +%s).000000000" ;; *) exec /bin/date "$@" ;; esac
STUB
chmod +x "$stub/wine" "$stub/xdotool" "$stub/ffmpeg" "$stub/date"
printf 'fake\n' > "$WORK/game.exe"
printf 'name=stubcap\nmetric=frame\nduration_ms=100\n' > "$WORK/stub.scn"
rc=0; out=$(PATH="$stub:$PATH" DISPLAY=:0 ORACLE_WINDOW_WAIT_S=0 sh "$CAPTURE" --scenario "$WORK/stub.scn" \
  --experimental-change-cadence --game "$WORK/game.exe" --out "$WORK/stub-out" 2>&1) || rc=$?
[ "$rc" -ne 0 ] || fail "failed extraction reported success: $out"
case "$out" in *"frame extraction failed"*) : ;; *) fail "no extraction-failure error: $out" ;; esac
echo "ok: failed frame extraction fails the capture"
# A clock without sub-second digits (BSD date: '%N' literal) must be refused
# before launch, not produce wrong checkpoint offsets.
bsd="$WORK/bsd"; mkdir -p "$bsd"
# shellcheck disable=SC2016  # literal $1/$@ belong to the generated stub
printf '#!/bin/sh\ncase "$1" in +%%N) echo N ;; *) exec /bin/date "$@" ;; esac\n' > "$bsd/date"
chmod +x "$bsd/date"
rc=0; out=$(PATH="$bsd:$stub:$PATH" DISPLAY=:0 ORACLE_WINDOW_WAIT_S=0 sh "$CAPTURE" --scenario "$WORK/stub.scn" \
  --experimental-change-cadence --game "$WORK/game.exe" --out "$WORK/bsd-out" 2>&1) || rc=$?
[ "$rc" -ne 0 ] || fail "non-GNU date accepted: $out"
case "$out" in *"needs GNU date"*) : ;; *) fail "no GNU-date error: $out" ;; esac
echo "ok: clock without sub-second digits refused"

# --- 5. invalid captures must be rejected, not silently PASS (finding 2) ----
# Single-sample CSVs: two of them used to compare as PASS (zero intervals/fps).
printf '%s\n0,present,0,0\n' "$HDR" > "$WORK/one.csv"
expect_rc 2 "single-sample capture must be rejected by summarize" -- \
  sh "$METRICS" summarize "$WORK/one.csv"
expect_rc 2 "comparing two single-sample captures must NOT PASS" -- \
  sh "$METRICS" compare "$WORK/one.csv" "$WORK/one.csv"
echo "ok: single-sample capture rejected"

# Decreasing / non-strictly-increasing timestamps must be rejected (not abs()'d).
printf '%s\n0,present,0,0\n1,present,0,100\n2,present,0,50\n' "$HDR" > "$WORK/back.csv"
expect_rc 2 "decreasing wall_ms must be rejected" -- sh "$METRICS" summarize "$WORK/back.csv"
printf '%s\n0,present,0,10\n1,present,0,10\n' "$HDR" > "$WORK/flat.csv"
expect_rc 2 "non-increasing (equal) wall_ms must be rejected" -- sh "$METRICS" summarize "$WORK/flat.csv"
echo "ok: non-increasing wall_ms rejected"

# Bad field types / mixed events must be rejected.
printf '%s\n0,present,0,0\n1,present,x,100\n' "$HDR" > "$WORK/badval.csv"
expect_rc 2 "non-integer value must be rejected" -- sh "$METRICS" summarize "$WORK/badval.csv"
printf '%s\n0,present,0,0\n1,bogus,0,100\n' "$HDR" > "$WORK/badev.csv"
expect_rc 2 "bad event token must be rejected" -- sh "$METRICS" summarize "$WORK/badev.csv"
printf '%s\n0,present,0,0\n1,scroll,0,100\n' "$HDR" > "$WORK/mixed.csv"
expect_rc 2 "mixed event tokens must be rejected" -- sh "$METRICS" summarize "$WORK/mixed.csv"
echo "ok: bad-type / mixed-event captures rejected"

# --- 6. an animation within tolerance must PASS (finding 3) -----------------
# 10 fps (engine) vs 9.8 fps (oracle) differ by ~2 %, inside the 5 % anim
# tolerance. The old code applied the 1 ms mean-interval check to anim samples
# too (intervals ~100 ms), so this would have FAILED. It must now PASS.
sh "$SYNTH" --metric anim --duration-ms 6000 --anim-fps 10   --out "$WORK/anim_e.csv"
sh "$SYNTH" --metric anim --duration-ms 6000 --anim-fps 9.8  --out "$WORK/anim_o.csv"
sh "$METRICS" compare "$WORK/anim_o.csv" "$WORK/anim_e.csv" >/dev/null \
  || fail "a ~2%% anim-fps difference must PASS within the 5%% anim tolerance"
echo "ok: anim within tolerance PASS"
# An anim difference BEYOND tolerance must still FAIL.
sh "$SYNTH" --metric anim --duration-ms 6000 --anim-fps 11 --out "$WORK/anim_fast.csv"
expect_rc 1 "an anim-fps difference beyond 5%% must FAIL" -- \
  sh "$METRICS" compare "$WORK/anim_e.csv" "$WORK/anim_fast.csv"
echo "ok: anim beyond tolerance FAIL(rc1)"
# The percentage is relative to the ORACLE (first arg), codex r3: oracle 10 vs
# engine 10.52 is +5.2 % and must FAIL (engine-relative it read 4.94 %);
# oracle 10 vs engine 10.45 (+4.5 %) and 9.55 (-4.5 %) must PASS.
sh "$SYNTH" --metric anim --duration-ms 6000 --anim-fps 10.52 --out "$WORK/anim_1052.csv"
sh "$SYNTH" --metric anim --duration-ms 6000 --anim-fps 10.45 --out "$WORK/anim_1045.csv"
sh "$SYNTH" --metric anim --duration-ms 6000 --anim-fps 9.55  --out "$WORK/anim_955.csv"
expect_rc 1 "oracle 10 vs engine 10.52 (+5.2%%) must FAIL" -- \
  sh "$METRICS" compare "$WORK/anim_e.csv" "$WORK/anim_1052.csv"
sh "$METRICS" compare "$WORK/anim_e.csv" "$WORK/anim_1045.csv" >/dev/null \
  || fail "oracle 10 vs engine 10.45 (+4.5%%) must PASS"
sh "$METRICS" compare "$WORK/anim_e.csv" "$WORK/anim_955.csv" >/dev/null \
  || fail "oracle 10 vs engine 9.55 (-4.5%%) must PASS"
echo "ok: anim pct is oracle-relative at both boundaries"

# summarize must work on a CSV in a READ-ONLY directory (scratch goes to a
# temp dir, CR #14).
rodir="$WORK/ro"; mkdir -p "$rodir"; cp "$WORK/anim_e.csv" "$rodir/c.csv"; chmod 555 "$rodir"
sh "$METRICS" summarize "$rodir/c.csv" >/dev/null || { chmod 755 "$rodir"; fail "summarize failed in a read-only dir"; }
chmod 755 "$rodir"
echo "ok: summarize works on a read-only capture dir"

# --- 7. REAL engine present timestamps vs the oracle (codex r2 finding 2) ----
# The logic --trace carries only the deterministic sim clock, so it is NOT a
# presentation measurement: adapt must refuse it. The engine's --present-trace
# records the real SDL present loop on the monotonic clock in the oracle schema.
# An injected render stall (--present-delay-ms) must change the comparison.
if [ -n "${ARCPORT:-}" ] && [ -x "$ARCPORT" ]; then
  eng_raw="$WORK/engine.trace.csv"
  "$ARCPORT" --trace "$eng_raw" --frames 30 >/dev/null 2>&1 || fail "arcport --trace failed"
  expect_rc 2 "adapt must refuse a sim-clock logic trace" -- sh "$METRICS" adapt "$eng_raw"
  expect_rc 2 "adapt must reject a non-engine-schema CSV" -- sh "$METRICS" adapt "$WORK/o.csv"

  # --present-trace with an output mode that returns first must be refused,
  # never silently skip the CSV (CR #14).
  expect_rc 2 "--present-trace with --trace must be refused" -- \
    "$ARCPORT" --trace "$WORK/x.trace" --frames 3 --present-trace "$WORK/x.pt"
  expect_rc 2 "--present-trace with --screenshot-internal must be refused" -- \
    "$ARCPORT" --screenshot-internal "$WORK/x.png" --frames 3 --present-trace "$WORK/x.pt"
  echo "ok: conflicting --present-trace modes refused"

  pt="$WORK/present.csv"; ptd="$WORK/present_delay.csv"
  rc=0
  SDL_VIDEODRIVER=dummy "$ARCPORT" --frames 120 --present-trace "$pt" >/dev/null 2>&1 || rc=$?
  if [ "$rc" -eq 3 ]; then
    echo "skip: arcport built without SDL2 — present-trace test needs SDL"
  else
    [ "$rc" -eq 0 ] || fail "arcport --present-trace failed (rc $rc)"
    SDL_VIDEODRIVER=dummy "$ARCPORT" --frames 60 --present-trace "$ptd" --present-delay-ms 40 \
      >/dev/null 2>&1 || fail "arcport --present-delay-ms failed"
    [ "$(head -n 1 "$pt")" = "$HDR" ] || fail "present-trace header '$(head -n 1 "$pt")' != '$HDR'"
    sh "$METRICS" summarize "$pt" >/dev/null || fail "present-trace is not a valid capture"
    sh "$SYNTH" --metric frame --duration-ms 3000 --out "$WORK/ora_present.csv"
    # The paced 60 Hz loop vs the oracle cadence: mean within tolerance.
    m=$(sh "$METRICS" summarize "$pt" | awk -F= '$1=="mean_ms"{print $2}')
    awk -v m="$m" 'BEGIN{d=m-16.667; if(d<0)d=-d; exit !(d<=1.0)}' \
      || fail "paced present mean_ms $m not within 1 ms of 16.667"
    # A 40 ms stall per present must make the oracle compare FAIL.
    expect_rc 1 "a stalled present loop must FAIL the oracle compare" -- \
      sh "$METRICS" compare "$WORK/ora_present.csv" "$ptd"
    echo "ok: measured present-trace; injected delay FAILs the compare"
  fi
else
  echo "skip: no ARCPORT binary (sh-only run) — engine present test needs the build"
fi

echo "oracle schema/compare test: OK"
