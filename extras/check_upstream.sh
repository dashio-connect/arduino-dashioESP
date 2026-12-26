#!/bin/sh
# Lists the esp-idf-dashio changes not yet carried across to DashioESP. Each ported file starts with a line
#    * Ported from esp-idf-dashio: <path> @ <commit>
# and this prints, for each, the esp-idf-dashio commits since <commit> that touched <path>. It also looks in the shared
# Dashio library beside DashioESP, which holds the crypto-free parts of sec/ and cert/, and in DashioGeneric (its mbed copy of
# sec_crypto_mbedtls.cpp).
# With -d it also prints their diff. After carrying a change across, update the commit in the file's note.
# Usage: extras/check_upstream.sh [-d] [path to esp-idf-dashio, default ~/Documents/esp-idf-dashio]
DIFF=0
[ "$1" = "-d" ] && DIFF=1 && shift
UP="${1:-$HOME/Documents/esp-idf-dashio}"
cd "$(dirname "$0")/.." || exit 1
[ -d "$UP/.git" ] || { echo "esp-idf-dashio not found at $UP"; exit 1; }
pending=0
for f in $(grep -rl '^ \* Ported from esp-idf-dashio:' src extras ../Dashio/src ../DashioGeneric/src 2>/dev/null | sort); do
	line=$(grep -m1 '^ \* Ported from esp-idf-dashio:' "$f")
	path=$(echo "$line" | sed -E 's/.*esp-idf-dashio: ([^ ]+) @ .*/\1/')
	commit=$(echo "$line" | sed -E 's/.* @ ([0-9a-f]+).*/\1/')
	if ! git -C "$UP" cat-file -e "$commit^{commit}" 2>/dev/null; then
		echo "$f: commit $commit not in esp-idf-dashio (pull it?)"; pending=1; continue
	fi
	log=$(git -C "$UP" log --oneline "$commit..HEAD" -- "$path")
	if [ -n "$log" ]; then
		pending=1
		echo "== $f  (from $path @ $commit)"
		echo "$log"
		[ $DIFF -eq 1 ] && git -C "$UP" diff "$commit..HEAD" -- "$path"
	fi
done
[ $pending -eq 0 ] && echo "Up to date with esp-idf-dashio $(git -C "$UP" rev-parse --short HEAD)."
exit $pending
