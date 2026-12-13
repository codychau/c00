#!/usr/bin/env bash
# 打 AppImage。
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT"
APP=server-toolbox
VERSION="${VERSION:-1.1.0}"
BUILD_DIR="${BUILD_DIR:-build}"
APPDIR="dist/AppDir"
OUT="dist/${APP}-${VERSION}-x86_64.AppImage"
QT_LIBS="$(qmake6 -query QT_INSTALL_LIBS)"
QT_PLUGINS="$(qmake6 -query QT_INSTALL_PLUGINS)"
QT_BINS="$(qmake6 -query QT_INSTALL_BINS)"
echo "==> Qt $(qmake6 -query QT_VERSION)  libs=$QT_LIBS"
if [ ! -x "$BUILD_DIR/$APP" ]; then
    echo "==> 未找到 $BUILD_DIR/$APP，先做 Release 构建"
    cmake -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
    cmake --build "$BUILD_DIR" -j"$(nproc)"
fi
echo "==> 铺 AppDir"
rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib" "$APPDIR/usr/plugins"
cp "$BUILD_DIR/$APP" "$APPDIR/usr/bin/"
if [ -x proxy-rs/target/release/llama-proxy ]; then
    cp proxy-rs/target/release/llama-proxy "$APPDIR/usr/bin/"
else
    echo "!! 未找到 llama-proxy，AI 代理功能在 AppImage 里会不可用" >&2
fi
if [ -x nasrs/target/release/nasrs ]; then
    cp nasrs/target/release/nasrs "$APPDIR/usr/bin/"
elif [ "${ALLOW_MISSING_NASRS:-0}" = "1" ]; then
    echo "!! 未找到 nasrs，NAS 页镜像引擎在 AppImage 里不可用（ALLOW_MISSING_NASRS=1 已确认）" >&2
else
    echo "!! 未找到 nasrs/target/release/nasrs —— 先跑 cargo build --release --manifest-path nasrs/Cargo.toml" >&2
    echo "   确实要打一个不含自研引擎的包，就设 ALLOW_MISSING_NASRS=1 再来" >&2
    exit 1
fi
cp packaging/$APP.desktop "$APPDIR/$APP.desktop"
cp packaging/$APP.svg     "$APPDIR/$APP.svg"
cp packaging/$APP.svg     "$APPDIR/.DirIcon"
SYSTEM_PREFIXES=(
    "linux-vdso" "ld-linux" "libc.so" "libm.so" "libdl.so" "libpthread.so"
    "librt.so" "libresolv" "libnsl" "libutil.so" "libgcc_s" "libstdc++"
    "libglib" "libgobject" "libgthread" "libgmodule" "libgio" "libglib-2.0"
    "libX" "libxcb" "libXau" "libXdmcp" "libdrm" "libGL" "libEGL" "libGLESv2"
    "libexpat" "libz.so" "libpng" "libfreetype" "libfontconfig" "libdbus-1"
    "libsystemd" "libmount" "libselinux" "libpcre2" "libavahi" "libcap"
    "libaudit" "libblkid" "libuuid" "libwayland" "libxkbcommon" "libinput"
    "libmtdev" "libevdev" "libts" "libdouble-conversion" "libmd4c"
    "libgraphite2" "libharfbuzz" "libsqlite3" "libssl" "libcrypto"
    "libicu" "libb2" "liblzma" "libbz2" "libevent" "libgomp" "libatomic"
    "libasound" "libpulse" "libspeechd" "libatspi" "libatk" "libcairo"
    "libpango" "libgdib" "libjpeg" "libtiff" "libwebp" "libopenjp2"
    "libcups" "libdconf" "libapparmor" "libseccomp"
)
is_system() {
    local f="$1"
    for p in "${SYSTEM_PREFIXES[@]}"; do
        case "$f" in "${p}"*) return 0 ;; esac
    done
    return 1
}
copy_lib() {
    local src="$1"
    [ -e "$src" ] || return 0
    local base; base="$(basename "$src")"
    case "$base" in
        *libc.so*|*libm.so*|*ld-linux*) return 0 ;;
    esac
    is_system "$base" && return 0
    if [ ! -e "$APPDIR/usr/lib/$base" ]; then
        cp -L "$src" "$APPDIR/usr/lib/$base" 2>/dev/null || return 0
        echo "    + $base"
        local dep
        for dep in $(ldd "$APPDIR/usr/lib/$base" 2>/dev/null | awk '{print $3}' | grep '^/'); do
            copy_lib "$dep"
        done
    fi
}
echo "==> 收集 Qt 库"
for dep in $(ldd "$APPDIR/usr/bin/$APP" | awk '{print $3}' | grep '^/'); do
    copy_lib "$dep"
done
echo "==> 收集 Qt 插件"
for p in platforms/platforms imageformats/imageformats styles/styles; do
    d="$QT_PLUGINS/$(dirname "$p")"
    n="$(basename "$p" | cut -d/ -f1)"
    [ -d "$d" ] || continue
    mkdir -p "$APPDIR/usr/plugins/$n"
    for so in "$d"/*.so; do
        [ -e "$so" ] || continue
        if [ "$n" = "platforms" ]; then
            case "$(basename "$so")" in
                libqxcb.so|libqwayland.so|libqminimal.so|libqoffscreen.so) ;;
                *) continue ;;
            esac
        fi
        cp -L "$so" "$APPDIR/usr/plugins/$n/" 2>/dev/null || true
        echo "    * $n/$(basename "$so")"
    done
done
FONTDIR="$APPDIR/usr/share/fonts/truetype/noto"
FONT_NAME=NotoColorEmoji.ttf
FONT_LIC="$APPDIR/usr/share/doc/noto-color-emoji/copyright"
EMOJI_FONT="${EMOJI_FONT:-auto}"
FONT_OK=0
if [ "$EMOJI_FONT" != "none" ]; then
    if [ -n "${EMOJI_FONT:-}" ] && [ "$EMOJI_FONT" != "auto" ] && [ -f "$EMOJI_FONT" ]; then
        src="$EMOJI_FONT"
    else
        src=""
        for c in \
            /usr/share/fonts/truetype/noto/$FONT_NAME \
            "$HOME/.local/share/fonts/$FONT_NAME" \
            build/fonts/$FONT_NAME; do
            [ -f "$c" ] && src="$c" && break
        done
        if [ -z "$src" ]; then
            src="$(find /usr/share/fonts -iname "$FONT_NAME" 2>/dev/null | head -1 || true)"
        fi
        if [ -z "$src" ] && command -v fc-list >/dev/null 2>&1; then
            src="$(fc-list : file family | grep -iE 'emoji|NotoColorEmoji' \
                   | head -1 | cut -d: -f1 || true)"
        fi
        if [ -z "$src" ] && command -v apt-get >/dev/null 2>&1; then
            echo "    本机无 emoji 字体，尝试用 apt 取 fonts-noto-color-emoji"
            mkdir -p build/fonts
            deb="$(ls build/fonts/fonts-noto-color-emoji_*.deb 2>/dev/null | head -1 || true)"
            if [ -z "$deb" ]; then
                ( cd build/fonts && apt-get download fonts-noto-color-emoji >/dev/null 2>&1 ) || true
                deb="$(ls build/fonts/fonts-noto-color-emoji_*.deb 2>/dev/null | head -1 || true)"
            fi
            if [ -n "$deb" ]; then
                rm -rf build/fonts/x && mkdir -p build/fonts/x
                dpkg-deb -x "$deb" build/fonts/x 2>/dev/null || true
                src="$(find build/fonts/x -name "$FONT_NAME" 2>/dev/null | head -1 || true)"
            fi
        fi
    fi
    if [ -n "$src" ] && [ -f "$src" ]; then
        mkdir -p "$FONTDIR" "$(dirname "$FONT_LIC")"
        cp -L "$src" "$FONTDIR/$FONT_NAME"
        mkdir -p "$APPDIR/usr/share/fontconfig" "$APPDIR/usr/share/fontconfig/cache"
        cat > "$APPDIR/usr/share/fontconfig/$APP-emoji.conf" <<FCONF
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "fonts.dtd">
<fontconfig>
  <include ignore_missing="yes">/etc/fonts/fonts.conf</include>
  <dir prefix="relative">../fonts/truetype/noto</dir>
  <cachedir prefix="relative">cache</cachedir>
  <match target="pattern">
    <test qual="any" name="family"><string>emoji</string></test>
    <edit name="family" mode="assign" binding="same"><string>Noto Color Emoji</string></edit>
  </match>
</fontconfig>
FCONF
        if command -v fc-cache >/dev/null 2>&1; then
            FONTCONFIG_FILE="$APPDIR/usr/share/fontconfig/$APP-emoji.conf" \
                fc-cache -f "$FONTDIR" >/dev/null 2>&1 \
                && echo "    + 字体缓存已预热" \
                || echo "    （fc-cache 预热未成功，首次启动会现场扫描）"
        fi
        echo "    + 字体 $(basename "$src") ($(du -h "$FONTDIR/$FONT_NAME" | cut -f1))"
        lic=""
        for c in \
            /usr/share/doc/fonts-noto-color-emoji/copyright \
            /usr/share/licenses/google-noto-emoji-fonts/LICENSE \
            /usr/share/licenses/google-noto-emoji-color-fonts/LICENSE; do
            [ -f "$c" ] && lic="$c" && break
        done
        if [ -z "$lic" ]; then
            lic="$(find build/fonts/x /usr/share/licenses -maxdepth 3 \
                   \( -iname 'LICENSE' -o -iname 'copyright' -o -iname 'OFL*' \) \
                   -path '*emoji*' 2>/dev/null | head -1 || true)"
        fi
        if [ -n "$lic" ]; then
            cp "$lic" "$FONT_LIC"
            echo "    + 许可证文本随附 ($(basename "$lic"))"
        else
            echo "!! 未找到字体许可证文本，再分发字体要求随附，自检会失败" >&2
        fi
        FONT_OK=1
    else
        echo "!! 找不到 emoji 字体：AppImage 里的图标在没装字体的机器上会是 □" >&2
        echo "   （要跳过这项检查设 EMOJI_FONT=none；要自带设 EMOJI_FONT=/path/to.ttf）" >&2
    fi
fi
echo "==> 写 AppRun"
cat > "$APPDIR/AppRun" <<'APPRUN'
here="$(dirname "$(readlink -f "$0")")"
export LD_LIBRARY_PATH="$here/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_PLUGIN_PATH="$here/usr/plugins${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"
export QT_TRANSLATION_PATH="$here/usr/translations"
export QT_AUTO_SCREEN_SCALE_FACTOR="${QT_AUTO_SCREEN_SCALE_FACTOR:-1}"
if [ -f "$here/usr/share/fontconfig/server-toolbox-emoji.conf" ]; then
    export FONTCONFIG_CONFIG="$here/usr/share/fontconfig/server-toolbox-emoji.conf"
fi
exec "$here/usr/bin/server-toolbox" "$@"
APPRUN
chmod +x "$APPDIR/AppRun"
TOOL="${APPIMAGETOOL:-build/appimagetool}"
if [ ! -x "$TOOL" ]; then
    echo "!! 找不到可执行的 appimagetool: $TOOL" >&2
    echo "   下载: curl -L -o build/appimagetool \\" >&2
    echo "     https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage" >&2
    echo "   然后 chmod +x build/appimagetool" >&2
    exit 1
fi
echo "==> 打包 $OUT"
rm -f "$OUT"
RUNTIME_ARGS=()
if [ -f "${RUNTIME_FILE:-build/runtime-x86_64}" ]; then
    RUNTIME_ARGS=(--runtime-file "${RUNTIME_FILE:-build/runtime-x86_64}")
    echo "    用本地 runtime: ${RUNTIME_FILE:-build/runtime-x86_64}"
else
    echo "    未找到本地 runtime，appimagetool 将尝试联网下载"
fi
ARCHFLAGS=x86_64 "$TOOL" --appimage-extract-and-run "${RUNTIME_ARGS[@]}" \
    "$APPDIR" "$OUT" 2>&1 | tail -6
if [ ! -f "$OUT" ]; then
    found="$(ls -t dist/*.AppImage 2>/dev/null | head -1 || true)"
    [ -n "$found" ] && mv "$found" "$OUT"
fi
echo "==> 自检"
LOG="dist/smoke.log"
fail() { echo "!! 自检失败: $1" >&2; [ -f "$LOG" ] && sed -n '1,6p' "$LOG" >&2; exit 1; }
[ -x "$APPDIR/AppRun" ]                              || fail "缺 AppRun"
grep -q 'LD_LIBRARY_PATH="$here/usr/lib' "$APPDIR/AppRun" \
    || fail "AppRun 没有把包内 usr/lib 加进 LD_LIBRARY_PATH（换台没装 Qt 的机器必炸）"
[ -f "$APPDIR/$APP.desktop" ]                        || fail "缺 .desktop（桌面环境不会认它）"
[ -f "$APPDIR/$APP.svg" ]                            || fail "缺图标"
for lib in libQt6Core.so.6 libQt6Gui.so.6 libQt6Widgets.so.6; do
    [ -f "$APPDIR/usr/lib/$lib" ] || fail "缺 $lib，目标机没装同版本 Qt 会起不来"
done
if [ ! -f "$APPDIR/usr/plugins/platforms/libqxcb.so" ] &&
   [ ! -f "$APPDIR/usr/plugins/platforms/libqwayland.so" ]; then
    fail "缺 xcb/wayland 平台插件（注意：缺了也不会报错，Qt 会静默用系统 Qt）"
fi
if [ "$EMOJI_FONT" != "none" ]; then
    [ "$FONT_OK" = 1 ]                     || fail "emoji 字体没能打包进去"
    [ -f "$FONT_LIC" ]                     || fail "缺字体许可证文本（再分发字体要求随附）"
fi
[ -x "$APPDIR/usr/bin/nasrs" ]           || fail "缺 nasrs 引擎（NAS 页镜像路线不可用）"
missing=""
for lib in "$APPDIR/usr/bin/server-toolbox" "$APPDIR/usr/lib"/libQt6*.so.6 \
           "$APPDIR/usr/plugins/platforms"/libqxcb.so; do
    [ -f "$lib" ] || continue
    line="$(LD_LIBRARY_PATH="$APPDIR/usr/lib" ldd "$lib" 2>/dev/null \
            | grep 'not found' | awk '{print $1}' || true)"
    for dep in $line; do
        skip=0
        for p in "${SYSTEM_PREFIXES[@]}"; do
            case "$dep" in "${p}"*) skip=1 ;; esac
        done
        case "$dep" in linux-vdso*|ld-linux*) skip=1 ;; esac
        [ "$skip" = 0 ] && missing="$missing $dep"
    done
done
[ -z "$missing" ] || fail "包内还缺这些依赖（目标机没装就起不来）:$missing"
echo "    ✅ AppDir 结构完整（AppRun / desktop / 图标 / Qt 库 / 平台插件 / emoji 字体 / nasrs）"
echo "    ✅ 依赖闭合：除留给宿主的系统库，包内没有 second-need 缺口"
export APPIMAGE_EXTRACT_AND_RUN=1
: > "$LOG"
timeout -s KILL 60 env QT_QPA_PLATFORM=offscreen "$OUT" > "$LOG" 2>&1 &
PID=$!
sleep 12
if kill -0 "$PID" 2>/dev/null; then
    kill -9 "$PID" 2>/dev/null || true; wait "$PID" 2>/dev/null || true
    ALIVE=1
else
    ALIVE=0
fi
[ "$ALIVE" = 1 ] || fail "启动后 12 秒内进程已退出"
grep -q 'parent must be in parent hierarchy' "$LOG" \
    && fail "出现 mapFrom 父子链告警"
echo "    ✅ 无头启动 12 秒未崩溃，无 mapFrom 告警"
echo
echo "==> 完成"
ls -lh "$OUT" | awk '{print "    " $5, $9}'
echo "    运行: ./$OUT"
echo "    无 FUSE 的环境（容器/CI）: APPIMAGE_EXTRACT_AND_RUN=1 ./$OUT"
