#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for test in motion keyboard calibrate grey; do
    "${CC:-cc}" -std=c11 -O2 "$test.c" -lm -o "$tmp/$test"
    "$tmp/$test"
done
