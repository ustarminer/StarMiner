#!/usr/bin/env bash
# Compiles and runs the tests of main/cloud on this computer. They need no miner, no network and no emulator.
#
#   cloud.sh [ROUNDS]      ROUNDS: how many broken messages to try (default 150000)
#
# Needs GCC with the address and undefined-behaviour sanitizers, and an activated ESP-IDF v5.5.2, because the
# firmware takes cJSON and mbed TLS from there.
#
# Copyright (C) 2026 StarMiner, https://github.com/ustarminer
# Written by SatSmith, https://github.com/satsmith
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
main=$(cd "$here/../../main" && pwd)
[ -d "${IDF_PATH:-}/components/mbedtls" ] || { echo "activate ESP-IDF first (IDF_PATH is not set)" >&2; exit 1; }
tls=$IDF_PATH/components/mbedtls/mbedtls
json=$IDF_PATH/components/json/cJSON
rounds=${1:-150000}
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

compile() { # source, object, more flags
    "${CC:-gcc}" -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all "${@:3}" \
        -DMBEDTLS_CONFIG_FILE='"mbedtls_host_config.h"' -I "$here" -I "$main" -I "$main/cloud" -I "$main/self_test" \
        -I "$tls/include" -I "$tls/library" -I "$json" -c "$1" -o "$out/$2.o"
}
link() { # program, objects
    "${CC:-gcc}" -fsanitize=address,undefined "${@:2}" "$out"/lib-*.o "$out/cloud_protocol.o" "$out/test_$1.o" -lm -o "$out/$1"
}

for f in md sha256 base64 platform_util constant_time platform; do compile "$tls/library/$f.c" "lib-$f" -w; done
compile "$json/cJSON.c" lib-cjson -w
compile "$main/self_test/errcode.c" lib-errcode -w
for f in cloud_protocol cloud_plan cloud_web; do
    compile "$main/cloud/$f.c" "$f" -Wall -Wextra -Werror -Wshadow -Wconversion -Wno-sign-conversion
    compile "$here/test_$f.c" "test_$f" -Wall -Wextra -Werror
done
link cloud_protocol
link cloud_plan "$out/cloud_plan.o"
link cloud_web "$out/cloud_web.o"

# Several at the same time. "noise" takes good messages, breaks them in every way, and looks what happens.
export ASAN_OPTIONS=malloc_context_size=3
jobs=()
"$out/cloud_protocol" & jobs+=($!)
"$out/cloud_plan" & jobs+=($!)
"$out/cloud_web" & jobs+=($!)
for seed in 1 2 3; do "$out/cloud_protocol" noise $((rounds / 3)) $seed & jobs+=($!); done
result=0
for job in "${jobs[@]}"; do wait "$job" || result=1; done
[ $result = 0 ] && echo "all good after $SECONDS s" || echo "something is wrong, see above"
exit $result
