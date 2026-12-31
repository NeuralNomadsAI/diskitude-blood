#!/usr/bin/env bash
# Builds dist/diskitude-blood-linux-x86_64. Needs `blood`, Clang 19+, wgpu-native in /usr/local and the
# development packages listed in .github/workflows/build.yml.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p dist
out=dist/diskitude-blood-linux-x86_64
# Blood targets AVX2 machines by default; this one runs on anything since 2009.
export BLOOD_CPU="${BLOOD_CPU:-x86-64-v2}"
blood --no-color build diskitude.main -o "$out"
strip "$out"
