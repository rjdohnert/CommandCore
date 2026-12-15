count=0
for value in 1 2 3 4; do count=$((count + 1)); if test "$value" -eq 2; then continue; fi; printf '%s\n' "$value"; if test "$count" -eq 3; then break; fi; done
printf 'count=%s\n' "$count"
