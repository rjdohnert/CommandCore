#!/usr/bin/env sh
set -eu

repo_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
output="$repo_dir/bin/test_posix_runtime"
trap 'rm -f "$output"' EXIT HUP INT TERM

mkdir -p "$repo_dir/bin"
cc -std=c11 -Wall -Wextra -Werror -pedantic \
  -I"$repo_dir/src/modules" \
  "$repo_dir/src/modules/cmdc_posix_runtime.c" \
  "$repo_dir/tests/portable/test_posix_runtime.c" \
  -o "$output"
"$output"
