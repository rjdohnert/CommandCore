#!/usr/bin/env sh
set -eu

repo_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
output="$repo_dir/bin/test_posix_core"
trap 'rm -f "$output"' EXIT HUP INT TERM

mkdir -p "$repo_dir/bin"
cc -std=c11 -Wall -Wextra -Werror \
  -I"$repo_dir/src/modules" \
  "$repo_dir/src/modules/cmdc_posix_portable.c" \
  "$repo_dir/tests/portable/test_posix_core.c" \
  -o "$output"
"$output"
python3 "$repo_dir/tests/portable/run_differential.py" --reference /bin/sh
