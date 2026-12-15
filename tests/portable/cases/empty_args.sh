show() { printf '<%s>|<%s>|<%s>\n' "$1" "$2" "$#"; }
show "" "two words" tail
