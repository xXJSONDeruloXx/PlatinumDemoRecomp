#!/bin/sh
# Run several set-ups at the same time: compare.sh RUNS_DIR GAME_DIR "common options" "name: options"...
here=$(dirname "$0"); runs=$1; game=$2; common=$3; shift 3
for setup in "$@"; do
    name=${setup%%:*}
    eval "python '$here/play.py' '$runs/$name' '$game' $common ${setup#*:}" > "$runs/$name.txt" 2>&1 &
done
wait
for setup in "$@"; do
    name=${setup%%:*}
    cat "$runs/$name.txt"; echo
    python "$here/sheet.py" "$runs/$name" 5
done
