#!/usr/bin/env bash
set -euo pipefail

tests_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_dir="$(cd "$tests_dir/.." && pwd)"
build_dir="$(mktemp -d)"
trap 'rm -rf "$build_dir"' EXIT

python3 "$tests_dir/generate_jni_stub_probes.py" "$build_dir/TestJNIStubProbes.inc"

"${CXX:-g++}" \
  -std=c++11 \
  -fPIC \
  -shared \
  -I"$repo_dir/JVMX2/include" \
  -I"$build_dir" \
  "$tests_dir/TestJNIEntrypoints.cpp" \
  -o "$tests_dir/TestJNIEntrypoints.so"
