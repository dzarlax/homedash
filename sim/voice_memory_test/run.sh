#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/voice-memory-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
${CXX:-c++} -std=c++17 -Wall -Wextra -I"$here/include" -I"$root/sim/esp_stubs" -I"$root/sim/voice_nvs_stubs" -I"$root/src" "$here/test.cpp" "$root/src/voice_view_model.cpp" "$root/src/voice_protocol.cpp" "$root/src/voice_fragments.cpp" "$root/src/voice_config.cpp" -o "$tmp/test"
for scenario in diagnostics boot paired-boot fragmented dma-startup allocation mutex task filter stop-before-start duplicate-start admission-reserve delayed-stop delayed-pressure missing-begin deferred-stop post-init sync-failure pressure paired-pressure dashboard-failure network-change wifi-loss destroy-failure; do
  "$tmp/test" "$scenario"
done
