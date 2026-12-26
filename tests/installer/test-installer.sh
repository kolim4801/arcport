#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Synthetic-fixture tests for tools/install/arcport-install.sh (B-005/B-006).
# Everything is generated at test time (fake files + a fake manifest) — no game
# data is touched or committed. Covers: good install, missing file, wrong hash,
# source-untouched (tree hash before/after), the 3-question flow in
# non-interactive mode (each flag changes only its own setting), config output,
# the stub-manifest abort, UAP md5 good/bad, the "never install into source"
# and "non-official UAP URL" guards, and that a failed UAP check aborts before
# any copy so a corrected re-run into the same path succeeds.
set -eu

HERE=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
INSTALLER="$HERE/../../tools/install/arcport-install.sh"
[ -f "$INSTALLER" ] || { echo "installer not found: $INSTALLER" >&2; exit 1; }

WORK=$(mktemp -d "${TMPDIR:-/tmp}/arcport-installtest.XXXXXX")
trap 'rm -rf -- "$WORK"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

pass=0; fail=0
ok()   { pass=$((pass+1)); printf 'ok   - %s\n' "$*"; }
bad()  { fail=$((fail+1)); printf 'FAIL - %s\n' "$*" >&2; }

# Checksum helpers with BSD/macOS fallbacks: sha256sum/md5sum are GNU coreutils,
# but stock macOS ships shasum/md5 instead. Mirrors the installer's own fallback
# so the suite runs anywhere the installer does (codex P2).
sha256_of()    { if command -v sha256sum >/dev/null 2>&1; then sha256sum -- "$1" | cut -d' ' -f1
                 else shasum -a 256 -- "$1" | cut -d' ' -f1; fi; }
sha256_stdin() { if command -v sha256sum >/dev/null 2>&1; then sha256sum; else shasum -a 256; fi; }
md5_of()       { if command -v md5sum >/dev/null 2>&1; then md5sum -- "$1" | cut -d' ' -f1
                 else md5 -q -- "$1"; fi; }
# Deterministic hash of a whole tree (sorted path + content hash) to prove the
# source install is byte-for-byte untouched.
tree_hash() { ( cd -- "$1" && find . -type f | LC_ALL=C sort | while IFS= read -r f; do
                  printf '%s  ' "$f"; sha256_of "$f"; done | sha256_stdin ); }

# ---- build a synthetic "clean GOG install" + matching manifest --------------
SRC="$WORK/src"
mkdir -p "$SRC/modules" "$SRC/data"
printf 'fake arcanum exe\n'        > "$SRC/Arcanum.exe"
printf 'fake dat one\n'            > "$SRC/Arcanum1.dat"
printf 'fake dat two\n'            > "$SRC/Arcanum2.dat"
printf 'fake module with space\n'  > "$SRC/modules/Dusty Dunes.dat"
printf 'fake loose proto\n'        > "$SRC/data/proto.tbl"

MANIFEST="$WORK/good.sha256"
{
  echo "# synthetic manifest"
  for rel in Arcanum.exe Arcanum1.dat Arcanum2.dat "modules/Dusty Dunes.dat" data/proto.tbl; do
    printf '%s  %s\n' "$(sha256_of "$SRC/$rel")" "$rel"
  done
} > "$MANIFEST"

SRC_BEFORE=$(tree_hash "$SRC")

# ---- stub downloader so UAP-URL tests never touch the network ---------------
# curl and wget both receive the URL as their final argument. The stub records
# it to $ARCPORT_TEST_DLLOG and exits non-zero, so the installer exercises host
# validation and the download call path with no real request.
STUBBIN="$WORK/stubbin"; mkdir -p "$STUBBIN"
cat > "$STUBBIN/curl" <<'STUB'
#!/bin/sh
eval "_url=\${$#}"
printf '%s\n' "$_url" >> "$ARCPORT_TEST_DLLOG"
exit 7
STUB
cp "$STUBBIN/curl" "$STUBBIN/wget"
chmod +x "$STUBBIN/curl" "$STUBBIN/wget"

run() { sh "$INSTALLER" "$@"; }   # returns the installer's exit code

# ---- 1. good install --------------------------------------------------------
DST="$WORK/dst-good"
if run --yes --source "$SRC" --data-dir "$DST" --manifest "$MANIFEST" >"$WORK/1.log" 2>&1; then
  allcopied=1
  for rel in Arcanum.exe Arcanum1.dat Arcanum2.dat "modules/Dusty Dunes.dat" data/proto.tbl; do
    [ -f "$DST/$rel" ] || { allcopied=0; echo "missing copied: $rel" >>"$WORK/1.log"; }
  done
  [ -f "$DST/arcport.cfg" ] || { allcopied=0; echo "no arcport.cfg" >>"$WORK/1.log"; }
  if [ "$allcopied" = 1 ]; then
    ok "good install copies all files + writes config"
  else
    bad "good install incomplete"; cat "$WORK/1.log" >&2
  fi
else
  bad "good install should succeed (rc $?)"; cat "$WORK/1.log" >&2
fi

# ---- 2. source left untouched ----------------------------------------------
if [ "$(tree_hash "$SRC")" = "$SRC_BEFORE" ]; then
  ok "source tree untouched after install"
else
  bad "source tree changed during install"
fi

# ---- 3. missing file -> clear error, rc 1 -----------------------------------
SRC_MISS="$WORK/src-missing"; cp -a "$SRC" "$SRC_MISS"; rm -f "$SRC_MISS/Arcanum2.dat"
if run --yes --source "$SRC_MISS" --data-dir "$WORK/dst-miss" --manifest "$MANIFEST" >"$WORK/3.log" 2>&1; then
  bad "missing file should abort"
else
  rc=$?
  if [ "$rc" = 1 ] && grep -q "Arcanum2.dat" "$WORK/3.log" && grep -qi "missing" "$WORK/3.log"; then
    ok "missing file aborts (rc 1) and names the file"
  else
    bad "missing-file error unclear (rc $rc)"; cat "$WORK/3.log" >&2
  fi
fi
if [ ! -d "$WORK/dst-miss" ] || [ -z "$(ls -A "$WORK/dst-miss" 2>/dev/null)" ]; then
  ok "no files copied when verification fails (missing)"
else
  bad "files were copied despite missing-file failure"
fi

# ---- 4. wrong hash -> clear error, rc 1 -------------------------------------
SRC_BAD="$WORK/src-wrong"; cp -a "$SRC" "$SRC_BAD"; printf 'tampered\n' > "$SRC_BAD/Arcanum1.dat"
if run --yes --source "$SRC_BAD" --data-dir "$WORK/dst-bad" --manifest "$MANIFEST" >"$WORK/4.log" 2>&1; then
  bad "wrong hash should abort"
else
  rc=$?
  if [ "$rc" = 1 ] && grep -qi "mismatch" "$WORK/4.log" && grep -q "Arcanum1.dat" "$WORK/4.log"; then
    ok "wrong hash aborts (rc 1) and names the file"
  else
    bad "wrong-hash error unclear (rc $rc)"; cat "$WORK/4.log" >&2
  fi
fi

# ---- 5. the 3-question flow: each flag changes only its own setting ---------
getcfg() { grep "^$2=" "$1/arcport.cfg" | cut -d= -f2-; }
base() { run --yes --source "$SRC" --manifest "$MANIFEST" --data-dir "$1" \
             --widescreen "$2" --input "$3" --coop "$4" >/dev/null 2>&1; }

base "$WORK/q-base" 1 controller 1
base "$WORK/q-ws"   0 controller 1   # only widescreen differs
base "$WORK/q-in"   1 mkb        1   # only input differs
base "$WORK/q-coop" 1 controller 2   # only coop differs

chk() { # dir  key  expected
  got=$(getcfg "$1" "$2"); [ "$got" = "$3" ] || { bad "cfg $2 expected '$3' got '$got' in $1"; return 1; }; return 0; }

# base config sanity
if chk "$WORK/q-base" resolution 960x600 && chk "$WORK/q-base" input_mode controller \
   && chk "$WORK/q-base" coop off; then ok "base non-interactive answers written"; fi

# widescreen flag: only resolution/widescreen change vs base
if chk "$WORK/q-ws" resolution 800x600 && chk "$WORK/q-ws" input_mode controller \
   && chk "$WORK/q-ws" coop off; then ok "--widescreen changes only its setting"; fi

# input flag: only input_mode changes vs base
if chk "$WORK/q-in" input_mode mkb && chk "$WORK/q-in" resolution 960x600 \
   && chk "$WORK/q-in" coop off; then ok "--input changes only its setting"; fi

# coop flag: only coop changes vs base
if chk "$WORK/q-coop" coop on && chk "$WORK/q-coop" resolution 960x600 \
   && chk "$WORK/q-coop" input_mode controller; then ok "--coop changes only its setting"; fi

# ---- 6. config always-installed fields --------------------------------------
if chk "$WORK/q-base" present fit,linear,60 && chk "$WORK/q-base" timing original \
   && chk "$WORK/q-base" mods uap202+highres15 && chk "$WORK/q-base" xp_per_hit off \
   && chk "$WORK/q-base" master_educator off && chk "$WORK/q-base" renderer gles2; then
  ok "always-installed fields present in config"
fi

# ---- 7. stub manifest (no entries) aborts clearly with B-052 ----------------
STUB="$WORK/stub.sha256"; printf '# no entries yet\n' > "$STUB"
if run --yes --source "$SRC" --data-dir "$WORK/dst-stub" --manifest "$STUB" >"$WORK/7.log" 2>&1; then
  bad "stub manifest should abort"
else
  if grep -q "B-052" "$WORK/7.log"; then
    ok "empty manifest aborts and points at B-052"
  else
    bad "stub-manifest error missing B-052 pointer"; cat "$WORK/7.log" >&2
  fi
fi

# 7b. the shipped vanilla manifest (handles stub state and populated B-052 state)
SHIPPED_GOG="$HERE/../../manifests/gog-1.0.7.4-en.sha256"
gog_entries=$(grep -cE '^[0-9a-fA-F]{64}  ' "$SHIPPED_GOG" 2>/dev/null || true)
if [ "$gog_entries" -eq 0 ]; then
  # stub state (B-052 pending): aborts clearly pointing at B-052
  if run --yes --source "$SRC" --data-dir "$WORK/dst-stub2" \
         --manifest "$SHIPPED_GOG" >"$WORK/7b.log" 2>&1; then
    bad "shipped stub manifest should abort"
  else
    if grep -q "B-052" "$WORK/7b.log"; then
      ok "shipped gog manifest stub aborts (B-052)"
    else
      bad "shipped stub error unclear"; cat "$WORK/7b.log" >&2
    fi
  fi
else
  # populated state (B-052 completed): validate hygiene + reject mismatched synthetic source
  # a) validate hygiene: every non-empty, non-# line matches ^[0-9a-f]{64}  [^/] and has no '..' traversal
  bad_fmt=$(grep -vE '^(#|[[:space:]]*$)' "$SHIPPED_GOG" | grep -vE '^[0-9a-f]{64}  [^/]' || true)
  bad_trav=$(grep -vE '^(#|[[:space:]]*$)' "$SHIPPED_GOG" | sed 's/^[0-9a-fA-F]\{64\}  //' | grep -E '(^|/)\.\.(/|$)' || true)
  if [ -n "$bad_fmt" ] || [ -n "$bad_trav" ]; then
    bad "shipped gog manifest hygiene violation (fmt: '$bad_fmt', traversal: '$bad_trav')"
  else
    ok "shipped gog manifest passes format and path-hygiene checks"
  fi

  # b) assert run fails with rc = 1 and 'verification FAILED', and nothing copied to dst-stub2
  if run --yes --source "$SRC" --data-dir "$WORK/dst-stub2" \
         --manifest "$SHIPPED_GOG" >"$WORK/7b.log" 2>&1; then
    bad "shipped gog manifest should fail against synthetic source"
  else
    rc=$?
    if [ "$rc" = 1 ] && grep -qi "verification FAILED" "$WORK/7b.log" \
       && { [ ! -d "$WORK/dst-stub2" ] || [ -z "$(ls -A "$WORK/dst-stub2" 2>/dev/null)" ]; }; then
      ok "populated gog manifest fails against synthetic source (rc 1, verification FAILED, nothing copied)"
    else
      bad "populated gog manifest verification behavior unexpected (rc $rc)"; cat "$WORK/7b.log" >&2
    fi
  fi
fi

# 7c. synthetic populated manifest with wrong/missing files fails rc 1 cleanly
SYNTH_POP="$WORK/synth-pop.sha256"
cat > "$SYNTH_POP" <<'EOF'
# synthetic manifest with valid format but missing / mismatching files
0000000000000000000000000000000000000000000000000000000000000001  Arcanum.exe
0000000000000000000000000000000000000000000000000000000000000002  nonexistent.file
EOF
if run --yes --source "$SRC" --data-dir "$WORK/dst-7c" --manifest "$SYNTH_POP" >"$WORK/7c.log" 2>&1; then
  bad "synthetic populated manifest with wrong/missing files should abort"
else
  rc=$?
  if [ "$rc" = 1 ] && grep -qi "verification FAILED" "$WORK/7c.log" \
     && { [ ! -d "$WORK/dst-7c" ] || [ -z "$(ls -A "$WORK/dst-7c" 2>/dev/null)" ]; }; then
    ok "manifest with valid format + wrong/missing files fails cleanly (rc 1, verification FAILED, nothing copied)"
  else
    bad "synthetic populated manifest failure unclear (rc $rc)"; cat "$WORK/7c.log" >&2
  fi
fi

# ---- 8. refuse to install INTO the source ----------------------------------
if run --yes --source "$SRC" --data-dir "$SRC/sub" --manifest "$MANIFEST" >"$WORK/8.log" 2>&1; then
  bad "installing into source should be refused"
else
  if grep -qi "source" "$WORK/8.log"; then
    ok "refuses to install into the source copy"
  else
    bad "into-source guard message unclear"; cat "$WORK/8.log" >&2
  fi
fi

# ---- 9. UAP md5 good / bad ---------------------------------------------------
UAPF="$WORK/uap.bin"; printf 'fake uap installer\n' > "$UAPF"
UMD5=$(md5_of "$UAPF")
if run --yes --source "$SRC" --data-dir "$WORK/dst-uap" --manifest "$MANIFEST" \
       --uap "$UAPF" --uap-md5 "$UMD5" >"$WORK/9.log" 2>&1; then
  if grep -qi "UAP 2.0.2 verified" "$WORK/9.log"; then
    ok "UAP verifies with correct md5"
  else
    bad "UAP good path did not confirm"; cat "$WORK/9.log" >&2
  fi
else
  bad "UAP good md5 should succeed (rc $?)"; cat "$WORK/9.log" >&2
fi
if run --yes --source "$SRC" --data-dir "$WORK/dst-uap2" --manifest "$MANIFEST" \
       --uap "$UAPF" --uap-md5 deadbeef >"$WORK/9b.log" 2>&1; then
  bad "UAP wrong md5 should abort"
else
  rc=$?
  if [ "$rc" = 1 ] && grep -qi "checksum" "$WORK/9b.log"; then
    ok "UAP wrong md5 aborts (rc 1)"
  else
    bad "UAP bad-md5 error unclear (rc $rc)"; cat "$WORK/9b.log" >&2
  fi
fi

# ---- 10. non-official UAP URL refused ---------------------------------------
if run --yes --source "$SRC" --data-dir "$WORK/dst-url" --manifest "$MANIFEST" \
       --uap-url "https://evil.example.com/uap.exe" >"$WORK/10.log" 2>&1; then
  bad "non-official UAP URL should be refused"
else
  if grep -qi "LEGAL" "$WORK/10.log"; then
    ok "non-official UAP URL refused (LEGAL §5)"
  else
    bad "non-official URL guard unclear"; cat "$WORK/10.log" >&2
  fi
fi

# ---- 11. manifest path traversal refused (check_rel) ------------------------
# A relpath with a ".." component or a leading "/" would escape --source / --data-dir;
# the installer must reject it before reading or writing anything.
TRAV="$WORK/trav.sha256"
printf '%s  ../escdir/escape\n' "$(sha256_of "$SRC/Arcanum.exe")" > "$TRAV"
if run --yes --source "$SRC" --data-dir "$WORK/dst-trav" --manifest "$TRAV" >"$WORK/11.log" 2>&1; then
  bad "manifest '..' path should be refused"
else
  rc=$?
  if [ "$rc" = 2 ] && grep -qi "unsafe manifest path" "$WORK/11.log" && [ ! -e "$WORK/escdir" ]; then
    ok "manifest '..' entry rejected (rc 2), nothing escaped the root"
  else
    bad "traversal guard unclear (rc $rc)"; cat "$WORK/11.log" >&2
  fi
fi

# ---- 12. manifest final line without trailing newline is honoured -----------
# `read` returns non-zero on an unterminated final line; the loop must still
# process it, otherwise that file is silently neither verified nor copied.
NONL="$WORK/nonl.sha256"
printf '%s  Arcanum.exe' "$(sha256_of "$SRC/Arcanum.exe")" > "$NONL"   # deliberately no "\n"
if run --yes --source "$SRC" --data-dir "$WORK/dst-nonl" --manifest "$NONL" >"$WORK/12.log" 2>&1; then
  if [ -f "$WORK/dst-nonl/Arcanum.exe" ] && grep -q "1 files verified" "$WORK/12.log"; then
    ok "manifest final line w/o trailing newline is verified + copied"
  else
    bad "no-newline final entry was skipped"; cat "$WORK/12.log" >&2
  fi
else
  bad "no-newline manifest should succeed (rc $?)"; cat "$WORK/12.log" >&2
fi

# ---- 13. UAP URL host validation (path-segment / userinfo spoofs) -----------
# A glob allow-list treats `*` as matching `/`, so an official domain placed in
# the PATH used to slip through. Validate the authority, not the whole string.
if run --yes --source "$SRC" --data-dir "$WORK/dst-url2" --manifest "$MANIFEST" \
       --uap-url "https://evil.example/terra-arcanum.com/uap.exe" >"$WORK/13.log" 2>&1; then
  bad "host-spoofing UAP URL (official domain in path) should be refused"
else
  if grep -qi "LEGAL" "$WORK/13.log"; then
    ok "host-spoofing UAP URL refused (official domain only in path)"
  else
    bad "host-spoof URL guard unclear"; cat "$WORK/13.log" >&2
  fi
fi
if run --yes --source "$SRC" --data-dir "$WORK/dst-url3" --manifest "$MANIFEST" \
       --uap-url "https://evil.example@moddb.com/uap.exe" >"$WORK/13b.log" 2>&1; then
  bad "UAP URL with userinfo should be refused"
else
  if grep -qi "userinfo or port" "$WORK/13b.log"; then
    ok "UAP URL with userinfo refused"
  else
    bad "userinfo URL guard unclear"; cat "$WORK/13b.log" >&2
  fi
fi
# A genuine official subdomain must NOT be refused by the host check; it then
# reaches the downloader. Stub curl/wget (no network) and prove acceptance by a
# downstream observable — the download invoked with the exact URL — rather than
# by the mere absence of "refusing".
DLLOG="$WORK/13c.dl"; : > "$DLLOG"
if ARCPORT_TEST_DLLOG="$DLLOG" PATH="$STUBBIN:$PATH" \
     sh "$INSTALLER" --yes --source "$SRC" --data-dir "$WORK/dst-url4" --manifest "$MANIFEST" \
        --uap-url "https://www.moddb.com/downloads/uap.exe" >"$WORK/13c.log" 2>&1; then
  bad "stubbed UAP download should fail after host acceptance (rc should be non-zero)"
  cat "$WORK/13c.log" >&2
else
  if ! grep -qi "refusing" "$WORK/13c.log" \
     && grep -qx "https://www.moddb.com/downloads/uap.exe" "$DLLOG"; then
    ok "official subdomain passes host check and the downloader is called with the URL"
  else
    bad "official subdomain host-check / download-invocation unclear"
    cat "$WORK/13c.log" >&2; cat "$DLLOG" >&2
  fi
fi

# ---- 14. into-source guard fires before creating dirs in the source ---------
# A nonexistent nested --data-dir under the source must be refused WITHOUT first
# mkdir-ing its parents inside the user's original install.
if run --yes --source "$SRC" --data-dir "$SRC/new/sub" --manifest "$MANIFEST" >"$WORK/14.log" 2>&1; then
  bad "installing into a nonexistent subdir of the source should be refused"
else
  if grep -qi "source" "$WORK/14.log" && [ ! -e "$SRC/new" ]; then
    ok "into-source guard refuses nested target without creating dirs in source"
  else
    bad "nested into-source guard failed or created dirs in source"; cat "$WORK/14.log" >&2
  fi
fi

# ---- 15. data-dir with an unresolved '..' that resolves into the source -----
# The component check rejects it before any mkdir, so nothing is created in or
# around the source. "$WORK/nope/../src" resolves to the source dir; an earlier
# version let the unresolved '..' slip past the string-prefix containment test.
if run --yes --source "$SRC" --data-dir "$WORK/nope/../src/extra" --manifest "$MANIFEST" >"$WORK/15.log" 2>&1; then
  bad "data-dir containing '..' should be refused"
else
  rc=$?
  if [ "$rc" = 2 ] && [ ! -e "$SRC/extra" ] && [ ! -e "$WORK/nope" ]; then
    ok "data-dir with '..' refused (rc 2); nothing created in or around the source"
  else
    bad "'..' data-dir guard failed (rc $rc)"; cat "$WORK/15.log" >&2
  fi
fi

# ---- 16. existing data-dir refused (D-041 requires a fresh dir) -------------
mkdir -p "$WORK/dst-exists"
if run --yes --source "$SRC" --data-dir "$WORK/dst-exists" --manifest "$MANIFEST" >"$WORK/16.log" 2>&1; then
  bad "existing data-dir should be refused"
else
  rc=$?
  if [ "$rc" = 2 ] && grep -qi "exist" "$WORK/16.log"; then
    ok "existing data-dir refused (fresh dir required, D-041)"
  else
    bad "existing-dir guard unclear (rc $rc)"; cat "$WORK/16.log" >&2
  fi
fi

# ---- 17. symlinked data-dir pointing at the source is refused ---------------
# A pre-existing symlink as the destination would let cp -p / the config write
# reach the source; requiring a fresh (nonexistent) dir rejects it up front.
ln -s "$SRC" "$WORK/dst-link"
if run --yes --source "$SRC" --data-dir "$WORK/dst-link" --manifest "$MANIFEST" >"$WORK/17.log" 2>&1; then
  bad "symlinked data-dir should be refused"
else
  rc=$?
  # Require the fresh-dir guard specifically (rc 2 + diagnostic): a later copy
  # failure must not be mistaken for the guard firing.
  if [ "$rc" = 2 ] && grep -qi "data-dir already exists" "$WORK/17.log"; then
    ok "symlinked data-dir refused by the fresh-dir guard before any copy"
  else
    bad "symlink guard unclear (rc $rc)"; cat "$WORK/17.log" >&2
  fi
fi
if [ "$(tree_hash "$SRC")" = "$SRC_BEFORE" ]; then
  ok "source untouched after symlinked-data-dir attempt"
else
  bad "source changed through a symlinked data-dir"
fi

# ---- 18. cleanup quotes temp paths (whitespace-safe) ------------------------
# With a TMPDIR containing a space, the UAP download temp dir must still be
# removed on exit. The old whitespace-split cleanup left it behind (and could
# rm -rf unrelated path fragments). Stubbed download => no network.
SPACETMP="$WORK/tmp with space"; mkdir -p "$SPACETMP"
DLLOG="$WORK/18.dl"; : > "$DLLOG"
if TMPDIR="$SPACETMP" ARCPORT_TEST_DLLOG="$DLLOG" PATH="$STUBBIN:$PATH" \
     sh "$INSTALLER" --yes --source "$SRC" --data-dir "$WORK/dst-space" --manifest "$MANIFEST" \
        --uap-url "https://www.moddb.com/downloads/uap.exe" >"$WORK/18.log" 2>&1; then
  bad "stubbed UAP download should fail (rc should be non-zero)"; cat "$WORK/18.log" >&2
else
  # Prove the download path actually ran (mktemp'd a dir, then invoked the stub
  # with the URL and reported the failure) — otherwise an early exit would leave
  # SPACETMP empty and the leak check would pass vacuously.
  left=$(find "$SPACETMP" -maxdepth 1 -name 'arcport-install.uap.*' 2>/dev/null | wc -l | tr -d ' ')
  if grep -qx "https://www.moddb.com/downloads/uap.exe" "$DLLOG" \
     && grep -qi "UAP download failed" "$WORK/18.log" && [ "$left" = 0 ]; then
    ok "cleanup removes the UAP temp dir under a whitespace-containing TMPDIR"
  else
    bad "whitespace-TMPDIR cleanup/path unclear ($left temp dir(s) left)"
    cat "$WORK/18.log" >&2; cat "$DLLOG" >&2
  fi
fi

# ---- 19. failed UAP verification leaves no destination; retry succeeds ------
# handle_mods runs BEFORE copy_files (codex re-review): a bad UAP checksum must
# abort while the destination is still untouched, so a corrected re-run is not
# blocked by the D-041 fresh-dir guard tripping on a half-populated dir.
RDST="$WORK/dst-retry"
if run --yes --source "$SRC" --data-dir "$RDST" --manifest "$MANIFEST" \
       --uap "$UAPF" --uap-md5 deadbeef >"$WORK/19a.log" 2>&1; then
  bad "bad UAP md5 should abort before copying"
else
  rc=$?
  if [ "$rc" = 1 ] && grep -qi "checksum" "$WORK/19a.log" && [ ! -e "$RDST" ]; then
    ok "bad UAP md5 aborts (rc 1) leaving no destination"
  else
    bad "bad-UAP abort left a destination or wrong rc ($rc)"; cat "$WORK/19a.log" >&2
  fi
fi
# corrected retry into the SAME path now succeeds (dir was never created above)
if run --yes --source "$SRC" --data-dir "$RDST" --manifest "$MANIFEST" \
       --uap "$UAPF" --uap-md5 "$UMD5" >"$WORK/19b.log" 2>&1; then
  if [ -f "$RDST/Arcanum.exe" ] && [ -f "$RDST/arcport.cfg" ] \
     && grep -qi "UAP 2.0.2 verified" "$WORK/19b.log"; then
    ok "corrected UAP retry into the same path succeeds"
  else
    bad "retry succeeded but install incomplete"; cat "$WORK/19b.log" >&2
  fi
else
  bad "corrected UAP retry should succeed (rc $?)"; cat "$WORK/19b.log" >&2
fi

# ---- summary ----------------------------------------------------------------
printf '\n# installer tests: %d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
