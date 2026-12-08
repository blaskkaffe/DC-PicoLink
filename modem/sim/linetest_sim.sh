#!/bin/sh
# tools/linetest.py against build/virtual_bench (the line test's hardware, simulated in real time).
# usage: sim/linetest_sim.sh [linetest.py options]     default: --to "V.32bis 14400" --seconds 8
cd "$(dirname "$0")/.."
./build/virtual_bench 40 50 > /tmp/dcm_vb.out 2> /tmp/dcm_vb.err &
VB=$!
trap 'kill $VB 2>/dev/null' EXIT
sleep 1
DUT=$(sed -n 1p /tmp/dcm_vb.out | awk '{print $3}')
REF=$(sed -n 2p /tmp/dcm_vb.out | awk '{print $2}')
[ $# -eq 0 ] && set -- --to "V.32bis 14400" --seconds 8
python3 tools/linetest.py --dut "$DUT" --ref "$REF" --out /tmp/dcm_linetest "$@"
