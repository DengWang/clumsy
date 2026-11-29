#!/bin/bash
# MinGW-w64 构建（本 fork 的首选构建方式，替代上游 zig 构建）。
# 工具链：winlibs zip 解压版（gcc/windres/make 全套），默认路径 E:\Download\mingw64，
# 可用 GCC/WINDRES 环境变量覆盖。产物在 build/x64_${CONF}_${SIGN}/，
# 与 exe 同目录的 WinDivert.dll/WinDivert64.sys/config.txt 为运行时必需件。
# 用法：bash scripts/build-mingw.sh          # Release + WinDivert A 签名
#       SIGN=B CONF=Debug bash scripts/build-mingw.sh
set -e
GCC=${GCC:-/e/Download/mingw64/bin/gcc.exe}
WINDRES=${WINDRES:-/e/Download/mingw64/bin/windres.exe}
SIGN=${SIGN:-A}     # WinDivert 驱动签名变体 A/B/C，Win10 正常模式用 A
CONF=${CONF:-Release}

REPO="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO"
OUT="build/x64_${CONF}_${SIGN}"

# 常量说明：
# -std=gnu99   老代码基，避免 gcc 16 默认 C23 的不兼容
# -mwindows    GUI 子系统，启动时不额外创建控制台黑框；保留 main() 作为程序入口
# -fexec-charset=GBK  旧版 IUP Windows 驱动使用系统 ANSI；源文件仍统一保存为 UTF-8
# 内嵌 requireAdministrator manifest，让 Windows 在创建进程时直接请求提权
# 从链接 specs 中精确移除 default-manifest.o，避免与应用内嵌清单冲突
mkdir -p "$OUT" build/tmp
"$WINDRES" -DNDEBUG -DX64 etc/clumsy.rc -O coff -o build/tmp/clumsy_res.o
"$GCC" -dumpspecs > build/tmp/clumsy.spec
sed -i 's/%{!shared:%:if-exists(default-manifest.o%s)}//g' build/tmp/clumsy.spec
"$GCC" -std=gnu99 -O2 -mwindows -fexec-charset=GBK -specs=build/tmp/clumsy.spec -o "$OUT/clumsy.exe" \
    src/bandwidth.c src/control.c src/divert.c src/domain.c src/drop.c src/duplicate.c src/elevate.c \
    src/filter_builder.c src/filter_presets.c \
    src/lag.c src/main.c src/mingw_shim.c src/ood.c src/packet.c src/reset.c \
    src/tamper.c src/throttle.c src/utils.c build/tmp/clumsy_res.o \
    -I"external/WinDivert-2.2.0-$SIGN/include" \
    -Iexternal/iup-3.30_Win64_mingw6_lib/include \
    external/iup-3.30_Win64_mingw6_lib/libiup.a \
    -L"external/WinDivert-2.2.0-$SIGN/x64" -lWinDivert \
    -lcomctl32 -lwinmm -lws2_32 -lgdi32 -lcomdlg32 -luuid -lole32
# 驱动加载后 Windows 可能短暂锁定文件；内容未变时不要重复覆盖。
for runtime_file in WinDivert.dll WinDivert64.sys; do
    src="external/WinDivert-2.2.0-$SIGN/x64/$runtime_file"
    if [ ! -f "$OUT/$runtime_file" ] || ! cmp -s "$src" "$OUT/$runtime_file"; then
        cp "$src" "$OUT/$runtime_file"
    fi
done
cp etc/config.txt "$OUT/"
mkdir -p "$OUT/presets"
cp presets/*.control "$OUT/presets/"
echo "built: $OUT/clumsy.exe"
