#!/bin/bash
# Host test of the ESP32's DCNet connection (dcnet.c as it is) against a made-up DCNet on this computer:
# see dcnet/harness.c. Needs gcc only. "-v" prints the box's status lines.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
cp "$here/../main/dcnet.c" "$out/"                      # away from the real app.h next to it
gcc -O1 -g -Wall -Wextra -Wno-unused-function -Wno-sign-compare -D_GNU_SOURCE ${DCNET_TEST_FLAGS:-} -I"$here/dcnet/stub" -I"$here/../../firmware" \
    "$out/dcnet.c" "$here/dcnet/harness.c" -lpthread -o "$out/dcnet_test"
timeout 180 "$out/dcnet_test" "$@"
