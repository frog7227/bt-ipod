#!/bin/bash
# The C version has to answer exactly like the Go version, which works in the
# car. The scripts are drives in a 2020 Chevrolet Bolt and a 2012 Cruze (without
# certificates and real titles), and random requests.
#   usage: compare.sh [log of ipod-bt ...]     needs: gcc go python3
set -eu
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -rf "$T" ../../ipod-bt/iapsrv/replay_test.go' EXIT
gcc -std=gnu11 -Wall -Wextra -g -fsanitize=address,undefined -fno-sanitize-recover=all replay.c ../src/iap.c -o "$T/replay"
cp replay_test.go ../../ipod-bt/iapsrv/
(cd ../../ipod-bt && go test -c -o "$T/go" ./iapsrv)
cp bolt-2020.txt "$T/bolt"; cp cruze-2012.txt "$T/cruze"
i=0
for log in "$@"; do i=$((i + 1)); python3 script.py log "$log" > "$T/log$i"; done
for seed in $(seq 20); do python3 script.py random $seed > "$T/random$seed"; done
for s in "$T"/bolt "$T"/cruze "$T"/log[0-9] "$T"/random*; do
	[ -e "$s" ] || continue
	"$T/replay" < "$s" > "$s.c.out"
	(cd "$T" && REPLAY=$s ./go -test.run TestReplay >/dev/null 2>&1)
	if cmp -s "$s.c.out" "$s.go.out"; then
		echo "same: $(basename "$s"), $(grep -c '^F' "$s") requests, $(grep -c '^  [>!]' "$s.go.out") answers and actions"
	else
		echo "DIFFERENT: $(basename "$s")"; diff "$s.go.out" "$s.c.out" | head -${LINES_SHOWN:-12}; exit 1
	fi
done
