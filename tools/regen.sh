#!/usr/bin/env bash
# Regen pipeline driver for MetalMarinesSNESRecomp.
#
# Regenerates banks from a tier's *.cfg and its ROM, then syncs that tier's
# funcs.h. Three tiers share this script: see --tier below.
#
# Flags:
#   --tier NAME            which tier to regenerate: "stock" (the default),
#                          "enhanced" (RedMage77's hack) or "unified" (the
#                          message-engine tier, tools/build_unified.py). Each
#                          has its own ROM, cfg directory and output tree.
#   --no-tests             skip the framework test suite (default: run it).
#   --strict-idempotent    regenerate into a temporary directory and require
#                          byte-identical output.
#   -h | --help             this message.
#
# Run from anywhere - paths resolve relative to this script's location.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

RUN_TESTS=1
STRICT_IDEMPOTENT=0
TIER=stock
want_tier=0
for arg in "$@"; do
  if [ "$want_tier" -eq 1 ]; then TIER="$arg"; want_tier=0; continue; fi
  case "$arg" in
    --tier) want_tier=1 ;;
    --tier=*) TIER="${arg#--tier=}" ;;
    --no-tests) RUN_TESTS=0 ;;
    --strict-idempotent) STRICT_IDEMPOTENT=1 ;;
    -h|--help)  sed -n '2,/^set -euo/p' "$0" | sed -n '/^# /p' | sed 's/^# //'; exit 0 ;;
    *) echo "regen.sh: unknown argument: $arg (try --help)" >&2; exit 2 ;;
  esac
done
if [ "$want_tier" -eq 1 ]; then
  echo "regen.sh: --tier needs a name (stock, enhanced, unified)" >&2; exit 2
fi

cd "$ROOT"

SNESRECOMP_ROOT="${SNESRECOMP_ROOT:-snesrecomp}"
TESTS="$SNESRECOMP_ROOT/tests/run_tests.py"
# Each tier is a different ROM with its own cfgs and its own output tree; the
# tiers never share generated C, because the same address is different code in
# each. docs/ENHANCED.md and docs/UNIFIED.md say what each one is.
case "$TIER" in
  stock)
    ROM="metalmarines.sfc";          CFG_DIR="recomp" ;;
  enhanced)
    ROM="metalmarines_enhanced.sfc"; CFG_DIR="recomp-enhanced" ;;
  unified)
    ROM="metalmarines_unified.sfc";  CFG_DIR="recomp-unified" ;;
  *)
    echo "regen.sh: unknown tier '$TIER' (stock, enhanced, unified)" >&2; exit 2 ;;
esac
OUT_DIR="src/gen${CFG_DIR#recomp}"   # recomp -> src/gen, recomp-X -> src/gen-X
FUNCS_H="$CFG_DIR/funcs.h"
echo "regen.sh: tier '$TIER' -- $ROM + $CFG_DIR -> $OUT_DIR"

if [ ! -f "$SNESRECOMP_ROOT/tools/v2_emit.py" ]; then
  echo "regen.sh: snesrecomp is not initialized; run 'bash tools/bootstrap.sh' first." >&2
  exit 1
fi

if [ ! -f "$ROM" ]; then
  echo "regen.sh: $ROM not found - stage the verified Metal Marines ROM at the repo root first." >&2
  if [ "$TIER" = unified ]; then
    echo "regen.sh: build it with 'python tools/build_unified.py -o $ROM'." >&2
  fi
  exit 1
fi

# Python interpreter: prefer python3 (macOS / most Linux have no bare `python`),
# but only one that runs. On Windows `python3` on PATH is usually the Microsoft
# Store stub in WindowsApps, which prints an install hint and exits 49 -- found
# first by `command -v`, it failed the whole regen (upstream #164).
if [ -z "${PYTHON:-}" ]; then
  for candidate in python3 python; do
    if "$candidate" -c '' >/dev/null 2>&1; then
      PYTHON="$candidate"
      break
    fi
  done
fi
if [ -z "${PYTHON:-}" ]; then
  echo "regen.sh: no python3/python interpreter found on PATH" >&2
  exit 1
fi

step() { echo; echo "=== $* ==="; }

# The analysis backend is no longer a choice: upstream retired the Python
# analyzer, and v2_emit.py rejects --analysis-backend python outright. The
# native one proves fewer callee exits (upstream #110, docs/UPSTREAM_REPORTS.md);
# this project states those exits in its cfgs (exit_mx_variant, proved by
# tools/dis65816_mx.py --verify-variant), so every tier emits 0 LLE variants.

step "Building native analyzer"
"$PYTHON" "$SNESRECOMP_ROOT/tools/build_native_analyzer.py"

step "Regenerating banks"
# LLE-first emitter (snesrecomp/docs/LLE_FIRST_ANALYSIS.md): --cfg-roots seeds
# the analysis closure from every declared `func` (currently none -- only
# auto_vectors) union'd with the architectural RESET/NMI/IRQ vectors. Whatever
# the analyzer cannot yet prove AOT-eligible keeps running correctly on the
# LLE interpreter tier; that tier is the correctness baseline, not this step.
"$PYTHON" "$SNESRECOMP_ROOT/tools/v2_emit.py" --rom "$ROM" \
    --cfg-dir "$CFG_DIR" --out-dir "$OUT_DIR" --cfg-roots

if [ "$TIER" = unified ]; then
  # The native message body reuses the emitter's own prologue, return epilogue
  # and per-block cycle charges rather than a hand-written copy of them, so
  # they are re-derived here whenever the generated C changes.
  step "Deriving the native shell"
  # --also: $00:DA20 is the stock "nothing" handler, which the engine's
  # dispatch points straight at rather than copying, so its cost lives
  # outside the engine's own span.
  "$PYTHON" tools/gen_native_shell.py --gen-dir "$OUT_DIR" --also DA20:DA24
fi

step "Syncing funcs.h"
"$PYTHON" "$SNESRECOMP_ROOT/tools/v2_sync_funcs_h.py" --cfg-dir "$CFG_DIR" \
    --out "$FUNCS_H"

# Every exit width the generated code continues at, proven independently.
# A disagreement is a likely miscompile (upstream #162 is one way to get one),
# but the C is written either way, so it is reported loudly, not fatal.
step "Checking exit widths"
if ! "$PYTHON" tools/check_exits.py --tier "$TIER"; then
  echo "regen.sh: WARNING -- the manifest records exit widths the prover" \
       "disproves; see above before trusting this build." >&2
fi

if [ "$STRICT_IDEMPOTENT" -eq 1 ]; then
  step "Checking idempotency"
  tmp_gen="$(mktemp -d)"
  "$PYTHON" "$SNESRECOMP_ROOT/tools/v2_emit.py" --rom "$ROM" \
      --cfg-dir "$CFG_DIR" --out-dir "$tmp_gen" --cfg-roots
  "$PYTHON" "$SNESRECOMP_ROOT/tools/v2_compare_output.py" \
      --expected "$OUT_DIR" --actual "$tmp_gen"
  rm -rf "$tmp_gen"
fi

if [ "$RUN_TESTS" -eq 1 ]; then
  step "Framework tests"
  case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*)
      # These four modules test snesrecomp's project scaffolder, CI generator
      # and benchmark tooling, not the recompiler or runtime, and on Windows
      # they fail for host reasons: they spawn "python3" (the Store alias),
      # import termios, and check an executable bit.
      # docs/UPSTREAM_REPORTS.md #9. Everywhere else the full list runs.
      # run_tests.py hands its arguments to pytest, which collects every
      # tests/**/test_*.py (it kept a TEST_MODULES list until 2026-09).
      skip="test_run_benchmark_pairs test_new_project test_rom_identity test_generate_ci"
      ignore=()
      for m in $skip; do ignore+=("--ignore=$(dirname "$TESTS")/$m.py"); done
      echo "skipping host-tool test modules on Windows: $skip"
      "$PYTHON" "$TESTS" -q "${ignore[@]}"
      ;;
    *) "$PYTHON" "$TESTS" ;;
  esac
fi

step "Done"
