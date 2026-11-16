#!/bin/bash
# Build mktb: bash build.sh            (Linux, or the MSYS2 MinGW64 shell on Windows)
# Needs a C++20 compiler, zstd and liblzma:
#   Debian/Ubuntu: apt install g++ libzstd-dev liblzma-dev
#   MSYS2:         pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-zstd mingw-w64-x86_64-xz
set -e
cd "$(dirname "$0")"
${CXX:-g++} -std=c++20 -O3 -march=native -pthread -Wall -Wextra -o mktb mktb.cpp -llzma -lzstd
echo "built $(pwd)/mktb"
