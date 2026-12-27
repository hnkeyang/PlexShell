#!/usr/bin/env bash
# PlexShell 构建脚本（MSYS2 UCRT64 / Git Bash）
# 用法：scripts/build.sh [debug|release] [clean]
# 环境变量：
#   PLEX_UCRT64        MSYS2 UCRT64 根目录（默认自动探测）
#   PLEX_BUILD_DIR     构建目录（默认 <repo>/build）
#   PLEX_BUILD_TYPE    默认 Debug（可被命令行 debug|release 覆盖）
#   PLEX_INSTALL_DIR   安装目录（默认 /d/apps/PlexShell；目录存在时才复制）
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

BUILD_TYPE="${PLEX_BUILD_TYPE:-Debug}"
BUILD_DIR="${PLEX_BUILD_DIR:-$ROOT/build}"
INSTALL_DIR="${PLEX_INSTALL_DIR:-/d/apps/PlexShell}"
DO_CLEAN=0

for arg in "$@"; do
    case "$arg" in
        debug|Debug) BUILD_TYPE=Debug ;;
        release|Release|RelWithDebInfo) BUILD_TYPE=Release ;;
        clean) DO_CLEAN=1 ;;
        -h|--help)
            cat <<'EOF'
用法: scripts/build.sh [debug|release] [clean]

  debug       使用 Debug 构建（默认，与现有 build 缓存一致）
  release     使用 Release 构建
  clean       先删除构建目录再重新配置

可用环境变量：PLEX_UCRT64、PLEX_BUILD_DIR、PLEX_BUILD_TYPE、PLEX_INSTALL_DIR
示例：
  scripts/build.sh
  scripts/build.sh release
  PLEX_UCRT64=C:/msys64/ucrt64 scripts/build.sh
EOF
            exit 0
            ;;
        *)
            echo "未知参数: $arg" >&2
            exit 2
            ;;
    esac
done

find_ucrt64() {
    if [ -n "${PLEX_UCRT64:-}" ] && [ -x "$PLEX_UCRT64/bin/gcc.exe" ]; then
        echo "$PLEX_UCRT64"
        return 0
    fi
    for c in /c/work/tools/msys64_good/ucrt64 /c/msys64/ucrt64 /d/msys64/ucrt64 /e/msys64/ucrt64; do
        if [ -x "$c/bin/gcc.exe" ]; then
            echo "$c"
            return 0
        fi
    done
    if command -v gcc >/dev/null 2>&1; then
        local gcc_path dir
        gcc_path="$(command -v gcc)"
        dir="$(cd "$(dirname "$gcc_path")/.." && pwd)"
        if [ -x "$dir/bin/gcc.exe" ]; then
            echo "$dir"
            return 0
        fi
    fi
    return 1
}

if ! UCRT="$(find_ucrt64)"; then
    echo "未找到 MSYS2 UCRT64 工具链（需要 bin/gcc.exe、bin/cmake.exe、bin/ninja.exe、bin/windres.exe）。" >&2
    echo "请安装 MSYS2 UCRT64 并通过 PLEX_UCRT64=/c/msys64/ucrt64 指定路径。" >&2
    exit 1
fi
export PATH="$UCRT/bin:$PATH"
UCRT_WIN="$(cygpath -m "$UCRT" 2>/dev/null || echo "$UCRT")"

for tool in gcc cmake ninja windres; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "缺少工具: $tool（MSYS2 路径: $UCRT）" >&2
        exit 1
    fi
done

if [ "$DO_CLEAN" = 1 ] && [ -d "$BUILD_DIR" ]; then
    echo "清理构建目录: $BUILD_DIR"
    rm -rf -- "$BUILD_DIR"
fi

# 正在运行的 PlexShell.exe 会锁住输出文件，链接前先结束。
if tasklist.exe 2>/dev/null | grep -qi "PlexShell.exe"; then
    cmd.exe //c "taskkill /F /IM PlexShell.exe >nul 2>&1" >/dev/null 2>&1 || true
    sleep 0.3
    echo "已结束运行中的 PlexShell.exe"
fi

echo "工具链: $UCRT_WIN"
echo "构建类型: $BUILD_TYPE"
echo "构建目录: $BUILD_DIR"

cmake -S "$ROOT" -B "$BUILD_DIR" -G Ninja \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
    -DCMAKE_C_COMPILER=gcc \
    -DCMAKE_RC_COMPILER=windres \
    -DCMAKE_PREFIX_PATH="$UCRT_WIN" \
    -DPLEX_MINGW_BIN="$UCRT_WIN/bin"

cmake --build "$BUILD_DIR"

TEST_EXE="$BUILD_DIR/plex_tests.exe"
if [ ! -x "$TEST_EXE" ]; then
    echo "未找到单元测试程序: $TEST_EXE" >&2
    exit 1
fi
echo "运行单元测试..."
"$TEST_EXE"

EXE="$BUILD_DIR/PlexShell.exe"
if [ -n "$INSTALL_DIR" ] && [ -d "$INSTALL_DIR" ]; then
    cp -f "$EXE" "$INSTALL_DIR/PlexShell.exe"
    echo "已安装: $INSTALL_DIR/PlexShell.exe"
fi

echo "构建完成: $EXE"
