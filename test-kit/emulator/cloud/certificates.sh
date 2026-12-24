#!/bin/bash
# Copyright (C) 2026 StarMiner, https://github.com/ustarminer
# Written by SatSmith, https://github.com/satsmith
# SPDX-License-Identifier: GPL-3.0-only
#
# Makes the certificates of the test cloud in a new folder. usage: certificates.sh FOLDER
#
#   authority.pem   the authority that the test build trusts, next to the usual ones
#   good            for the server cloud.test, signed by this authority
#   other-name      signed by it as well, but for another server
#   stranger        for cloud.test, but signed by an authority that nobody knows
#   self-signed     for cloud.test, signed by itself
#
# They are made anew for every build and exist nowhere else. Nobody can use them for anything.
set -euo pipefail
mkdir -p "$1" && cd "$1"
new_key=(-newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes)

authority() { openssl req -x509 "${new_key[@]}" -days 90 -subj "/O=StarMiner test/CN=$2" -keyout "$1.key" -out "$1.pem"; }
server() { # file, name of the server, authority
    openssl req -new "${new_key[@]}" -subj "/CN=$2" -keyout "$1.key" -out "$1.csr"
    openssl x509 -req -in "$1.csr" -CA "$3.pem" -CAkey "$3.key" -set_serial "0x$(openssl rand -hex 8)" -days 90 \
        -extfile <(printf 'subjectAltName=DNS:%s\n' "$2") -out "$1.pem"
}
{
    authority authority "test authority"
    authority unknown "unknown authority"
    server good cloud.test authority
    server other-name other.test authority
    server stranger cloud.test unknown
    openssl req -x509 "${new_key[@]}" -days 90 -subj "/CN=cloud.test" -addext "subjectAltName=DNS:cloud.test" -keyout self-signed.key -out self-signed.pem
} 2> certificates.log || { cat certificates.log >&2; exit 1; }
rm -f -- *.csr
