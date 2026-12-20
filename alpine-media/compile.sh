#!/bin/sh
set -eu
if ! test -e /tmp/pkg/include/curlpp/Easy.hpp; then
 sed -i "s/, CURLOPT_CLOSEPOLICY>/, static_cast<CURLoption>(CURLOPT_CLOSEPOLICY)>/" curlpp-0.8.1/include/curlpp/Options.hpp
 cmake -G Ninja -S curlpp-0.8.1 -B cpp -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_INSTALL_PREFIX=/tmp/pkg
 cmake --build cpp --target install -j3
fi
cmake -G Ninja -S qBittorrent -B build -DGUI=OFF -DSTACKTRACE=OFF -DPLUGINS=OFF -DWEBUI=ON -DCMAKE_PREFIX_PATH=/tmp/pkg -DFETCHCONTENT_SOURCE_DIR_MINIOCPP=/tmp/minio-cpp-0.4.0 -DCMAKE_BUILD_TYPE=None
cmake --build build --target qbt_app -j6
build/qbittorrent-nox --version
