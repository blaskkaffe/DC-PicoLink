#!/bin/sh
# The DC-PicoLink version, one string for the cable, the ESP32, dccheck and the file names:
#   0.FEATURE.FIX.BUILD-<commit>, e.g. 0.5.1.37-50aab3b
# 0.FEATURE.FIX is in the file VERSION (raised by hand: FEATURE for a milestone or large change,
# FIX for a smaller one); BUILD counts the commits since VERSION last changed, so it goes up with
# every merge to main and starts at 0 again when VERSION is raised. -dirty: uncommitted changes.
cd "$(dirname "$0")/.." || exit 1
base=$(tr -d ' \r\n' < VERSION 2>/dev/null)
[ -n "$base" ] || base=0.0.0
h=$(git rev-parse --short=7 HEAD 2>/dev/null) || { echo "$base.0-unknown"; exit 0; }
vc=$(git log -1 --format=%H -- VERSION 2>/dev/null)
n=0
[ -n "$vc" ] && n=$(git rev-list --count "$vc..HEAD" 2>/dev/null || echo 0)
d=; git diff --quiet HEAD -- 2>/dev/null || d=-dirty
echo "$base.$n-$h$d"
