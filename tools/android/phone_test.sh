#!/usr/bin/env bash
# Tests the two Android builds of Ironfang on a phone, in the terminal app Termux:  bash test.sh
#
# It needs no root and writes only into the folder log/ next to itself. It takes about five minutes, most of
# them pauses that let the phone cool down. The folder contains (docs/tooling.md, "Testing on a phone"):
#   armv8/, armv8-dotprod/   ironfang, perft_test, tt_test, search_test
#   expected-bench           the bench that every build has to reach
# The lines between the two rulers at the end are the result.

cd "$(dirname "$0")" || exit 1
mkdir -p log && rm -f log/*.txt
CPUINFO=${CPUINFO:-/proc/cpuinfo}   # another file only to try out this script
EXPECTED=$(cat expected-bench)
PAIRS=10                            # speed comparisons of the two builds
PAUSE=8                             # seconds of rest before every speed run
failed=0

say() { echo "$*" | tee -a log/summary.txt; }
prop() { /system/bin/getprop "$1" 2>/dev/null; }

# result <name> <0 if good>: one line of the summary.
result() {
    if [ "$2" -eq 0 ]; then say "$1: ok"; else say "$1: FAILED"; failed=1; fi
}

# on_core <core> <command...>: runs a command on one core only. The mask is hexadecimal, which both Termux's
# and Android's own taskset understand.
TASKSET=$(command -v taskset || echo /system/bin/taskset)
on_core() {
    local mask
    mask=$(printf '%x' $((1 << $1)))
    shift
    "$TASKSET" "$mask" "$@"
}

# speed <core> <build> [depth]: runs bench and prints "<positions> <positions per second>", or "0 0".
speed() {
    on_core "$1" "./$2/ironfang" bench $3 2>>log/errors.txt |
        awk '/^Bench:/ { n = $2; s = $4 } END { print n + 0, s + 0 }'
}

echo "-------------------- copy from here --------------------"
say "Ironfang phone test"
say "phone: $(prop ro.product.model), $(prop ro.soc.model) $(prop ro.board.platform), Android $(prop ro.build.version.release)"
say "kernel $(uname -r), memory pages of $(getconf PAGE_SIZE 2>/dev/null) bytes, cores: $(grep 'CPU part' "$CPUINFO" | awk '{ printf "%s ", $NF }')"

if grep -qw asimddp "$CPUINFO"; then
    say "asimddp: yes"
    builds="armv8 armv8-dotprod"
else
    say "asimddp: no, so only armv8 can run"
    builds="armv8"
fi
best=${builds##* }

# 1. The test programs, both builds side by side.
echo "(tests, up to a minute)"
for b in $builds; do
    for t in perft tt search; do
        "./$b/${t}_test" >"log/$b-$t.txt" 2>&1
        echo $? >"log/$b-$t-status.txt"
    done &
done
wait
for b in $builds; do
    for t in perft tt search; do result "$b $t test" "$(cat "log/$b-$t-status.txt")"; done
done

# 2. Four threads at once, and searches that end by the command stop. Five searches with a time limit, the
# first of a position with a mate in two, then five without one.
echo "(four threads, 15 seconds)"
{
    echo "setoption name Threads value 4"
    for fen in "kbK5/pp6/1P6/8/8/8/8/R7 w - - 0 1" \
        "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 10" \
        "4rrk1/pp1n3p/3q2pQ/2p1pb2/2PP4/2P3N1/P2B2PP/4RRK1 b - - 7 19" \
        "8/pp2r1k1/2p1p3/3pP2p/1P1P1P1P/P5KR/8/8 w - - 0 1" \
        "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 11"; do
        echo "position fen $fen"
        echo "go movetime 1500"
        sleep 2
    done
    for _ in 1 2 3 4 5; do
        echo "go infinite"
        sleep 1
        echo "stop"
    done
    echo "quit"
} | "./$best/ironfang" >log/threads.txt 2>&1
status=$?
moves=$(grep -c '^bestmove [a-h][1-8][a-h][1-8]' log/threads.txt)
[ $status -eq 0 ] && [ "$moves" -eq 10 ] && grep -q 'score mate 2 ' log/threads.txt &&
    ! grep -q 'info string error\|search failed' log/threads.txt
result "$best four threads ($moves of 10 moves)" $?

# 3. The fastest core: a short bench on each one. Android may forbid some of them.
echo "(looking for the fastest core)"
core=-1
top=0
list=""
for ((c = 0; c < 32; c++)); do
    [ -d "/sys/devices/system/cpu/cpu$c" ] || continue
    allowed=$(on_core "$c" grep Cpus_allowed_list /proc/self/status 2>/dev/null | awk '{ print $2 }')
    if [ "$allowed" != "$c" ]; then
        list="$list $c:-"
        continue
    fi
    set -- $(speed "$c" armv8 9)
    nps=$2
    list="$list $c:$((nps / 1000))"
    if [ "$nps" -gt "$top" ]; then
        top=$nps
        core=$c
    fi
done
say "thousand positions per second on each core:$list"

# 4. Bench and speed: pairs of runs on the fastest core. Every second pair starts with the other build, so
# that a phone that gets slower while it warms up favours neither.
if [ "$core" -lt 0 ]; then
    result "running on one core" 1
else
    echo "(speed, about four minutes; leave the phone alone)"
    wrong=0
    for ((i = 1; i <= PAIRS; i++)); do
        order=$builds
        [ $((i % 2)) -eq 0 ] && [ "$builds" != armv8 ] && order="armv8-dotprod armv8"
        for b in $order; do
            sleep $PAUSE
            set -- $(speed "$core" "$b")
            nodes=$1
            nps=$2
            [ "$nodes" = "$EXPECTED" ] || wrong=$((wrong + 1))
            echo "$i $b $nodes $nps" >>log/speed.txt
            echo "  pair $i $b: bench $nodes, $nps per second"
        done
    done
    result "bench $EXPECTED in every run ($wrong wrong)" $wrong
    awk -v core="$core" '
        { v[$2, $1] = $4; sum[$2] += $4; n = $1; if ($1 > pairs / 2) late[$2] += $4; else early[$2] += $4 }
        END {
            printf "speed on core %d: armv8 %d per second", core, sum["armv8"] / n
            if ("armv8-dotprod" in sum) {
                printf ", armv8-dotprod %d per second\n", sum["armv8-dotprod"] / n
                for (i = 1; i <= n; i++) {
                    r = v["armv8", i] ? v["armv8-dotprod", i] / v["armv8", i] : 0
                    mean += r / n; squares += r * r / n; faster += (r > 1)
                    if (i == 1 || r < low) low = r
                    if (i == 1 || r > high) high = r
                }
                d = squares - mean * mean
                sd = d > 0 ? sqrt(d * n / (n - 1)) : 0
                printf "armv8-dotprod against armv8: x%.3f +- %.3f (pairs %.3f to %.3f, faster in %d of %d)",
                       mean, 2.26 * sd / sqrt(n), low, high, faster, n
            }
            printf "\nsecond half against first half (heat): x%.3f\n", early["armv8"] ? late["armv8"] / early["armv8"] : 0
        }' pairs=$PAIRS log/speed.txt | tee -a log/summary.txt
fi

[ -s log/errors.txt ] && say "messages: $(head -c 300 log/errors.txt)"
if [ $failed -eq 0 ]; then say "ALL OK"; else say "SOMETHING FAILED, details are in the folder log"; fi
echo "--------------------- copy to here ---------------------"
