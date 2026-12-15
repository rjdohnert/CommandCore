shell_value=local
export EXPORTED_VALUE=visible
printf '%s\n' "$shell_value"
sh -c 'echo "$EXPORTED_VALUE"'
