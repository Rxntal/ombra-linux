#!/bin/sh
# Makes build/linux-release/Ombra-Linux-x86_64.tar.gz. Run from the repository's root.
set -eu
build=build/linux-release
name=Ombra-Linux-x86_64
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS="-ffile-prefix-map=$PWD=." -DCMAKE_C_FLAGS="-ffile-prefix-map=$PWD=."
cmake --build "$build"
"$build/src/linux/ombra-tests"
rm -rf "$build/$name"
mkdir -p "$build/$name"
install -s -m755 "$build/src/linux/ombra" "$build/src/linux/ombra-ui" "$build/$name/"
install -m755 src/linux/packaging/install.sh "$build/$name/"
cp src/linux/packaging/*.in LICENSE THIRD-PARTY-NOTICES* "$build/$name/"
cp docs/img/ombra-mark.svg "$build/$name/io.github.zyrecx.Ombra.svg"
tar -C "$build" --owner=0 --group=0 --numeric-owner -czf "$build/$name.tar.gz" "$name"
echo "$build/$name.tar.gz"
