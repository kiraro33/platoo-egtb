#!/bin/bash
# Generate every Makruk table with up to 5 pieces (Khuns included) and pack it for the engine.
#   bash generate_all.sh <dir> [threads]
# Writes <SIG>.mktbz (xz, used while generating) and <SIG>.mktbe (zstd, read by the engine)
# into <dir>. Tables already on disk are skipped, so the script can be restarted.
# Peak memory 4.5 GB; about 2.5 hours on 24 threads.
set -e
D="${1:?usage: generate_all.sh <dir> [threads]}"
T="${2:-$(nproc)}"
B="$(cd "$(dirname "$0")" && pwd)/mktb"
mkdir -p "$D"
P=(R S N M); sigs=()
# 3-4 pieces without Bia
for a in "${P[@]}"; do sigs+=("K${a}vK"); done
for i in 0 1 2 3; do for j in $(seq $i 3); do sigs+=("K${P[$i]}${P[$j]}vK"); done; done
for a in "${P[@]}"; do for b in "${P[@]}"; do sigs+=("K${a}vK${b}"); done; done
# 3-4 pieces with Bia (P)
sigs+=("KPvK")
for a in R S N M P; do sigs+=("KP${a}vK" "KPvK${a}" "K${a}vKP"); done
# 5 pieces without Bia: 3 v 0 and 2 v 1
for i in 0 1 2 3; do for j in $(seq $i 3); do for k in $(seq $j 3); do sigs+=("K${P[$i]}${P[$j]}${P[$k]}vK"); done; done; done
for i in 0 1 2 3; do for j in $(seq $i 3); do for b in "${P[@]}"; do sigs+=("K${P[$i]}${P[$j]}vK${b}"); done; done; done
# 5 pieces with Bia
Q=(R S N M P)
for i in 0 1 2 3 4; do for j in $(seq $i 4); do sigs+=("K${Q[$i]}${Q[$j]}PvK"); done; done
for i in 0 1 2 3 4; do for j in $(seq $i 4); do for b in "${Q[@]}"; do
  s="K${Q[$i]}${Q[$j]}vK${b}"; [[ "$s" == *P* ]] && sigs+=("$s")
done; done; done
# Sub-tables (captures, promotions to Met) are generated on demand.
for s in "${sigs[@]}"; do "$B" gen "$s" -t "$T" -d "$D"; done
cd "$D"
for s in $(ls *.mktbz *.mktb 2>/dev/null | sed 's/\.mktbz\?$//' | sort -u); do
  [ -f "$s.mktbe" ] || "$B" pack "$s" -t "$T" -d "$D"
done
echo "$(ls "$D"/*.mktbe | wc -l) .mktbe files, $(du -ch "$D"/*.mktbe | tail -1 | cut -f1)"
