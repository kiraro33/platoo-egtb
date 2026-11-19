#!/bin/bash
# Build mktb: bash build.sh            (Linux, or the MSYS2 MinGW64 shell on Windows)
# Needs a C++20 compiler and zstd:
#   Debian/Ubuntu: apt install g++ libzstd-dev
#   MSYS2:         pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-zstd
# ARCH=x86-64-v3 bash build.sh  for another -march (default: native)
set -e
cd "$(dirname "$0")"
${CXX:-g++} -std=c++20 -O3 -march=${ARCH:-native} -pthread -Wall -Wextra -o mktb mktb.cpp -lzstd
echo "built $(pwd)/mktb"
