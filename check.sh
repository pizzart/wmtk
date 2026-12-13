#!/usr/bin/env bash
# Pre-build checks: clang-format (in place) + clang-tidy over wmtk sources.
# Run before ./deploy.sh:
#
#   ./check.sh              # format in place, tidy --fix
#   ./check.sh --tidy-only  # tidy only (--fix)
#   ./check.sh --format-only
#   ./check.sh --dry-run    # no writes: format --dry-run, tidy report-only (no --fix)
#
# Env (same names/defaults as deploy.sh):
#   WMTK_BUILD_DIR   build dir holding compile_commands.json (default build-mingw)
#
# Normal runs apply tidy fixes (--fix) and format in place; --dry-run
# writes nothing. Warnings do not fail the script (WarningsAsErrors is
# '' in .clang-tidy) unless CLANG_TIDY_WARNINGS_AS_ERRORS=1.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

BUILD_DIR="${WMTK_BUILD_DIR:-build-mingw}"

DO_FORMAT=1
DO_TIDY=1
DO_DRY_RUN=0
for arg in "$@"; do
  case "$arg" in
    --format-only) DO_TIDY=0 ;;
    --tidy-only) DO_FORMAT=0 ;;
    --dry-run) DO_DRY_RUN=1 ;;
    -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
    *) echo "error: unknown arg: $arg" >&2; exit 2 ;;
  esac
done

# Own sources only (vendored lib/ excluded). Generated headers excluded:
# src/tsc_commands.h (gen_tsc_commands.py), src/lua/lua_signatures.h
# (gen_wmtk_d.py, regenerated at build time).
mapfile -t FORMAT_FILES < <(
  find src -maxdepth 2 \( -name '*.cpp' -o -name '*.h' \) \
    ! -name 'lua_signatures.h' ! -name 'tsc_commands.h' | sort
)
mapfile -t TIDY_FILES < <(printf '%s\n' "${FORMAT_FILES[@]}" | grep '\.cpp$')

if (( DO_FORMAT )); then
  echo "clang-format: ${#FORMAT_FILES[@]} files"
  if (( DO_DRY_RUN )); then
    clang-format --dry-run --Werror "${FORMAT_FILES[@]}"
  else
    clang-format -i "${FORMAT_FILES[@]}"
    clang-format --dry-run --Werror "${FORMAT_FILES[@]}"
  fi
fi

if (( DO_TIDY )); then
  # clang-tidy needs a compilation database; configure like deploy.sh
  # does if none exists yet
  if [[ ! -f "$BUILD_DIR/compile_commands.json" ]]; then
    echo "configuring $BUILD_DIR (no compile_commands.json)"
    cmake -S . -B "$BUILD_DIR" -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-toolchain.cmake \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DLUAJIT_DISABLE_SSE2=ON
  fi

  EXTRA=()
  if (( ! DO_DRY_RUN )); then
    EXTRA+=(--fix)
  fi
  if [[ "${CLANG_TIDY_WARNINGS_AS_ERRORS:-0}" == "1" ]]; then
    EXTRA+=(--warnings-as-errors='*')
  fi

  echo "clang-tidy: ${#TIDY_FILES[@]} files (config: .clang-tidy, fix=$((1 - DO_DRY_RUN)))"
  clang-tidy -p "$BUILD_DIR" "${EXTRA[@]}" "${TIDY_FILES[@]}"

  # --fix edits can break formatting, re-format after tidy
  if (( ! DO_DRY_RUN )); then
    clang-format -i "${FORMAT_FILES[@]}"
  fi
fi

echo "check.sh: done"
