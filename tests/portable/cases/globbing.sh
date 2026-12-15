for value in *.txt
do
    printf '%s\n' "$value"
done
printf 'literal=%s\n' \*.txt
