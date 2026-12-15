IFS=:
values=one:two:three
for value in $values
do
    printf '<%s>\n' "$value"
done
