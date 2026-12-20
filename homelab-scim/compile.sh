#!/usr/bin/env bash
# Compile inside a build environment matching the consuming image's libc.
set -euo pipefail
cd "$(dirname "$0")"
out=$(realpath -m "${1:-build}")
mkdir -p "$out/include/nlohmann"
cd "$out/include"
curl -fsSL --retry 3 https://raw.githubusercontent.com/yhirose/cpp-httplib/v0.28.0/httplib.h -o httplib.h
curl -fsSL --retry 3 https://raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp -o nlohmann/json.hpp
sha256sum -c <<'CHECK'
9e5cafaa227dad5c10e837990a736cecaff03258f50d37067cedeee1dba5d344  httplib.h
aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63  nlohmann/json.hpp
CHECK
cd - >/dev/null
flags=(-std=c++17 -pthread -fPIC -fvisibility=hidden -I"$out/include")
link=()
if [[ -e /etc/alpine-release ]]; then link=(-static-libstdc++ -static-libgcc); else flags+=(-mtls-dialect=gnu);fi
g++ "${flags[@]}" -c model.cpp -o "$out/model.o"
g++ "${flags[@]}" test.cpp "$out/model.o" -o "$out/test"
"$out/test"
g++ "${flags[@]}" -c listener.cpp -o "$out/listener.o"
g++ -shared -pthread "$out/listener.o" "$out/model.o" -o "$out/directory.so" "${link[@]}"
