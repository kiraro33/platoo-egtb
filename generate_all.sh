#!/bin/bash
# Generate every Makruk table with up to N pieces (Khuns included), format version 2.
#   bash generate_all.sh <dir> [threads] [max pieces, default 5]
# Writes <SIG>.mkts (and <SIG>.mktr for tables with Bia) and <SIG>.json into <dir>.
# Every file is read back and checked by mktb. Tables already on disk are skipped
# (loaded as sub-tables), so the script can be restarted.
set -e
D="${1:?usage: generate_all.sh <dir> [threads] [max pieces]}"
T="${2:-$(nproc)}"
N="${3:-5}"
B="$(cd "$(dirname "$0")" && pwd)/mktb"
mkdir -p "$D"
for s in $("$B" list "3-$N"); do
  [ -f "$D/$s.mkts" ] && [ -f "$D/$s.json" ] && continue
  "$B" gen "$s" -t "$T" -d "$D"
done
echo "$(ls "$D"/*.mkts | wc -l) tables, $(du -ch "$D"/*.mkt? | tail -1 | cut -f1)"
