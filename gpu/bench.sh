#!/bin/bash
# Tries the settings that matter on your GPU and compares with the CPU engine. Writes bench.txt.
# For the CPU numbers, build the viewer first: (cd ../viewer/source && cargo build --release)
cd "$(dirname "$0")" || exit 1
CPU=../viewer/source/target/release/life-multicore
[ -x ./clife_gpu ] || { echo "Build it first: make"; exit 1; }
{
    nvidia-smi --query-gpu=name,driver_version,memory.total,pcie.link.gen.current --format=csv 2>/dev/null
    grep -m1 'model name' /proc/cpuinfo
    for job in "tetris 19660800" "raycaster 7864320" "cube 7864320"; do
        read -r p every <<<"$job"
        if [ -x $CPU ]; then
            echo "== $p, CPU, 1 core";    $CPU ../patterns/$p.mc --bench $every --cores 1
            echo "== $p, CPU, all cores"; $CPU ../patterns/$p.mc --bench $every
        fi
        for o in "--blocks 1" "" "--wide 512" "--wide 4096" "--wide 1 --wide-leaf 1"; do
            echo "== $p, GPU $o"
            # shellcheck disable=SC2086
            ./clife_gpu ../patterns/$p.mc --every $every --pictures 5 $o
        done
    done
} 2>&1 | tee bench.txt
