#!/usr/bin/env bash
# Gauntlet of an Ironfang ref against CCRL-anchored engines (tools/gauntlet/anchors.tsv).
#   tools/gauntlet/run.sh <ref> [sets=a,b] [rounds=150] [tc=40+0.4]
# sets: comma-separated set letters and/or opponent names from anchors.tsv (e.g. b or berserk,reckless).
# One fastchess run, Ironfang as the seed: in each round every opponent of the chosen sets gets one
# opening, played with both colours, so 150 rounds = 300 games per opponent, interleaved (a
# partial run stays balanced). No opening is used twice: fastchess cuts the book to its number of
# rounds and starts it again when it runs out, so it is given one round per opening needed and some
# to spare, and is stopped here after the games asked for (the few still being played are dropped).
# 1 thread, Hash as ./dev (16 / 64 / 128 MiB for base <= 10 / <= 40 / more), balanced book 8moves_v3 (Fishtest's, random
# order). Engines live in .dev/engines/<dir>/ (anchors.tsv: pinned sources and sha256).
# Every engine is closed after its game (restart=on): fastchess would otherwise keep idle copies of
# each opponent open, and with many opponents they fill the memory.
# options: comma-separated Name=Value UCI options ('-' none).
# cmd "lowerpromo:<bin>" runs the engine behind lowerpromo.py (Willow 4.0 writes d7d8Q).
# Then: tools/gauntlet/fit.py .dev/runs/gauntlet-*.pgn (all runs together, one rating).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
dev=$root/.dev
ref=${1:?usage: run.sh <ref> [sets] [rounds] [tc]}
sets=${2:-a,b}
rounds=${3:-150}
tc=${4:-40+0.4}
base=${tc%%+*}
hash=$(awk -v b="$base" 'BEGIN { print (b <= 10 ? 16 : b <= 40 ? 64 : 128) }')
bin=$("$root/dev" build "$ref" | tail -1)
stamp=gauntlet-$(date +%Y%m%d-%H%M%S)
args=()
opponents=0
while IFS=$'\t' read -r name _ _ _ _ _ set dir cmd opts _; do
  [[ $name == name ]] && continue
  [[ ",$sets," == *",$set,"* || ",$sets," == *",$name,"* ]] || continue
  opponents=$((opponents + 1))
  d=$dev/engines/$dir
  extra=()
  [[ $opts != - ]] && for o in ${opts//,/ }; do extra+=("option.$o"); done
  if [[ $cmd == lowerpromo:* ]]; then
    args+=(-engine "name=$name" "dir=$d" "cmd=$here/lowerpromo.py" "args=$d/${cmd#lowerpromo:}" "${extra[@]}")
  else
    args+=(-engine "name=$name" "dir=$d" "cmd=$d/$cmd" "${extra[@]}")
  fi
done < "$here/anchors.tsv"
echo "$stamp: $ref ($bin) sets=$sets rounds=$rounds tc=$tc hash=$hash log=$dev/runs/$stamp.log"
cd "$dev"
pairs=$((rounds * opponents))
"$dev/fastchess/fastchess" \
  -tournament gauntlet -seeds 1 \
  -engine name=ironfang "cmd=$bin" "${args[@]}" \
  -each "tc=$tc" proto=uci restart=on option.Hash="$hash" option.Threads=1 \
  -openings "file=$dev/books/8moves_v3.pgn" format=pgn order=random \
  -repeat -recover -concurrency 14 -rounds $((pairs + 14)) \
  -pgnout "file=$dev/runs/$stamp.pgn" \
  > "$dev/runs/$stamp.log" 2>&1 &
pid=$!
trap 'kill -INT $pid 2>/dev/null' INT TERM
while kill -0 $pid 2>/dev/null; do
  finished=$(grep -c '^Finished game' "$dev/runs/$stamp.log" || true)
  [[ $finished -ge $((pairs * 2)) ]] && kill -INT $pid 2>/dev/null
  sleep 5
done
