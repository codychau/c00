#!/usr/bin/env bash
# 从源码编 mergerfs，放进 live。
set -euo pipefail
POOL="http://deb.debian.org/debian/pool/main/m/mergerfs/"
WORK=$(mktemp -d /tmp/mergerfs-build.XXXXXX)
trap 'rm -rf "$WORK"' EXIT
NEWEST=$(curl -sSL "$POOL" | grep -o 'mergerfs_[0-9.]*\.orig\.tar\.gz' | sort -V | tail -1)
[ -n "$NEWEST" ] || { echo "认不出 pool 里最新的源码包，脚本要改"; exit 1; }
VER=${NEWEST#mergerfs_}; VER=${VER%.orig.tar.gz}
echo "== 源码：$NEWEST（$VER）=="
curl -sSL -o "$WORK/$NEWEST" "$POOL/$NEWEST"
tar xzf "$WORK/$NEWEST" -C "$WORK"
cd "$WORK/mergerfs-$VER"
./buildtools/update-version
make clean > /dev/null
make -j"$(nproc)" CXXFLAGS="-O2 -pipe -fstack-protector-strong -std=c++17 -MMD -MP" > "$WORK/make.log" 2>&1 \
    || { echo "编译失败"; tail -25 "$WORK/make.log"; exit 1; }
strip build/mergerfs
V=$(./build/mergerfs --version | head -1)
case "$V" in
    "mergerfs v$VER") ;;
    *) echo "自检失败：--version 说「$V」，期望 v$VER"; exit 1 ;;
esac
for d in /work/live /work/engine; do
    [ -d "$d" ] || continue
    install -m 755 build/mergerfs "$d/.mergerfs.new"
    mv -f "$d/.mergerfs.new" "$d/mergerfs"
    echo "== 已放 $d/mergerfs =="
done
ls -l /work/live/mergerfs
ldd /work/live/mergerfs
