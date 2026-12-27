#!/bin/bash
# Compares this engine with fields calculated by the original CPU engine (viewer/source/src/tiles.rs), cell for cell.
#   ./test.sh         CPU threads, in several shapes: under a minute with 4 cores, needs g++ 11 or later
#   ./test.sh cuda    the CUDA build on your GPU
cd "$(dirname "$0")" || exit 1
P=../patterns T=$(mktemp -d) bad=0
trap 'rm -rf "$T"' EXIT
F="-std=c++20 -march=native -pthread"
check() { # name, checksum by the original engine, program, arguments...
    local out; out=$("${@:3}" --check 2>&1)
    if [ "$1" = clean-ups ] && ! grep -q ' [1-9][0-9]* clean-ups' <<<"$out"; then echo "WRONG $1: there were none"; touch "$T/bad"
    elif [ "$(grep CHECK <<<"$out" | tail -1 | sed 's/.*sum //')" = "$2" ]; then echo "ok    $1"
    else echo "WRONG $1"; echo "$out" | tail -4; touch "$T/bad"; fi
}
round() { # prefix, program and options: tetris and the raycaster
    check "$1 tetris, small steps" 96c821b65697dc8c "${@:2}" $P/tetris.mc --every 60 --pictures 7
    check "$1 tetris"    ee93751724f69d79 "${@:2}" $P/tetris.mc    --every 245760 --pictures 5
    check "$1 raycaster" e8a08ee37673ba31 "${@:2}" $P/raycaster.mc --every 122880 --pictures 3
}
others() {
    check "$1 cube"      9f9957cb80d26d65 "${@:2}" $P/cube.mc      --every 122880 --pictures 3
    check "$1 fire"      0561039db473e06e "${@:2}" $P/fire.mc      --every 122880 --pictures 3
    check "$1 hills"     49d7ef011209c358 "${@:2}" $P/hills.mc     --every 122880 --pictures 3
}
if [ "$1" = cuda ]; then
    G=./clife_gpu
    [ -x $G ] || { echo "Build it first: make"; exit 1; }
    round "all blocks:" $G; others "all blocks:" $G
    round "one block:" $G --blocks 1; others "one block:" $G --blocks 1
    check "everything shared" ee93751724f69d79 $G $P/tetris.mc --every 245760 --pictures 5 --wide 1 --wide-leaf 1
    check "short launches"    ee93751724f69d79 $G $P/tetris.mc --every 245760 --pictures 5 --slice 2
    check "clean-ups"         a8768b0e1626d66f $G $P/tetris.mc --every 245760 --pictures 16 --memory 96
else
    g++ -O3 $F -DNT=1 clife_gpu.cpp -o "$T/one" & g++ -O2 $F -DNT=4 clife_gpu.cpp -o "$T/four" & wait
    round "one thread:" "$T/one" &
    others "one thread:" "$T/one" &
    check "clean-ups" a8768b0e1626d66f "$T/one" $P/tetris.mc --every 245760 --pictures 16 --memory 96 &
    check "one block of four threads" 96c821b65697dc8c "$T/four" $P/tetris.mc --every 60 --pictures 7 --blocks 1 &
    wait
    # These have more threads, so they come after the others.
    check "four blocks, everything shared" ee93751724f69d79 "$T/one" $P/tetris.mc --every 245760 --pictures 5 --blocks 4 --wide 1 --wide-leaf 1 --slice 5 &
    check "two blocks of four threads" 96c821b65697dc8c "$T/four" $P/tetris.mc --every 60 --pictures 7 --blocks 2 --wide 8 --wide-leaf 1 --slice 5 &
    wait
fi
[ -e "$T/bad" ] && bad=1
[ $bad = 0 ] && echo "All fields are the same as the original engine's."
exit $bad
