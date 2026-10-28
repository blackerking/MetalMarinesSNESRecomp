#!/usr/bin/env bash
# Apply the patches/ series to the pinned snesrecomp submodule.
#
# See patches/README.md for why these live outside the submodule and when a
# patch is the right tool at all. Idempotent: a patch that is already applied
# is skipped, so this is safe to run from bootstrap.sh every time.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SUB="$ROOT/snesrecomp"

if [ ! -d "$SUB/.git" ] && [ ! -f "$SUB/.git" ]; then
  echo "apply_runtime_patches.sh: $SUB is not initialized; run bootstrap.sh" >&2
  exit 1
fi

shopt -s nullglob
patches=("$ROOT"/patches/*.patch)
if [ ${#patches[@]} -eq 0 ]; then
  echo "No patches to apply."
  exit 0
fi

applied=0 skipped=0
for p in "${patches[@]}"; do
  name="$(basename "$p")"
  if git -C "$SUB" apply --reverse --check "$p" >/dev/null 2>&1; then
    echo "  already applied: $name"
    skipped=$((skipped + 1))
  elif git -C "$SUB" apply --check "$p" >/dev/null 2>&1; then
    git -C "$SUB" apply "$p"
    echo "  applied:         $name"
    applied=$((applied + 1))
  else
    echo "apply_runtime_patches.sh: $name does not apply to snesrecomp at" \
         "$(git -C "$SUB" rev-parse --short HEAD) -- the pin moved, or the" \
         "submodule tree was edited by hand" >&2
    exit 1
  fi
done

printf '%d applied, %d already present.\n' "$applied" "$skipped"
