#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
testdir="$(mktemp -d)"
trap 'rm -rf "$testdir"' EXIT
"${CC:-cc}" -std=c99 -Wall -Wextra -Werror -Isrc \
    src/filter_builder.c tests/filter_builder_test.c -o "$testdir/filter-builder-test"
"$testdir/filter-builder-test"
"${CC:-cc}" -std=c99 -Wall -Wextra -Werror -Isrc \
    src/filter_presets.c tests/filter_presets_test.c -o "$testdir/filter-presets-test"
"$testdir/filter-presets-test" "$testdir/targets.dat"
