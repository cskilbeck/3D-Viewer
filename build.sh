#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

CONFIG="all"
RUN_CHECK=0
CLEAN=0
RECONFIGURE=0
STATIC_RUNTIME=0

usage() {
    cat <<'EOF'
Usage: ./build.sh [debug|release|all] [options]

Builds 3D-Viewer (both Debug and Release by default).

Options:
  --check        Run `3D-Viewer --check models` after each build
  --clean        Rebuild targets from scratch (--clean-first), keeping cached OCCT
  --reconfigure  Force re-running CMake configure
  --static       Link statically with runtime libraries (-DSTATIC_RUNTIME=ON)
  -h, --help     Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        debug|Debug)
            CONFIG="debug"
            shift
            ;;
        release|Release)
            CONFIG="release"
            shift
            ;;
        all|All)
            CONFIG="all"
            shift
            ;;
        --check)
            RUN_CHECK=1
            shift
            ;;
        --clean)
            CLEAN=1
            shift
            ;;
        --reconfigure)
            RECONFIGURE=1
            shift
            ;;
        --static)
            STATIC_RUNTIME=1
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown argument: $1" >&2
            usage >&2
            exit 1
            ;;
    esac
done

if ! command -v cmake >/dev/null 2>&1; then
    echo "Error: cmake not found in PATH." >&2
    exit 1
fi

GENERATOR="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then
    GENERATOR="Ninja"
fi

OS="$(uname -s)"
EXTRA_CMAKE_ARGS=()

if [[ "$OS" == "Darwin" ]]; then
    if [[ -z "${CC:-}" || -z "${CXX:-}" ]]; then
        LLVM_PREFIX=""
        if command -v brew >/dev/null 2>&1; then
            LLVM_PREFIX="$(brew --prefix llvm@21 2>/dev/null || brew --prefix llvm 2>/dev/null || true)"
        fi
        if [[ -z "$LLVM_PREFIX" ]]; then
            for candidate in /opt/homebrew/opt/llvm@21 /opt/homebrew/opt/llvm /usr/local/opt/llvm@21 /usr/local/opt/llvm; do
                if [[ -x "$candidate/bin/clang++" ]]; then
                    LLVM_PREFIX="$candidate"
                    break
                fi
            done
        fi
        if [[ -z "$LLVM_PREFIX" || ! -x "$LLVM_PREFIX/bin/clang++" ]]; then
            echo "Error: Homebrew LLVM (clang++) not found. Install it with: brew install llvm@21" >&2
            echo "Or set CC and CXX explicitly before running this script." >&2
            exit 1
        fi
        EXTRA_CMAKE_ARGS+=("-DCMAKE_C_COMPILER=$LLVM_PREFIX/bin/clang")
        EXTRA_CMAKE_ARGS+=("-DCMAKE_CXX_COMPILER=$LLVM_PREFIX/bin/clang++")
        echo "Using LLVM toolchain: $LLVM_PREFIX"
    else
        EXTRA_CMAKE_ARGS+=("-DCMAKE_C_COMPILER=$CC")
        EXTRA_CMAKE_ARGS+=("-DCMAKE_CXX_COMPILER=$CXX")
    fi
fi

if [[ "$STATIC_RUNTIME" -eq 1 ]]; then
    EXTRA_CMAKE_ARGS+=("-DSTATIC_RUNTIME=ON")
fi

build_config() {
    local build_type="$1"
    local lower
    lower="$(echo "$build_type" | tr '[:upper:]' '[:lower:]')"
    local build_dir="$SCRIPT_DIR/build-$lower"
    local cache_file="$build_dir/CMakeCache.txt"

    echo ""
    echo "=== Building $build_type ($build_dir) ==="

    if [[ "$RECONFIGURE" -eq 1 || "$STATIC_RUNTIME" -eq 1 || ! -f "$cache_file" ]]; then
        cmake -G "$GENERATOR" -S "$SCRIPT_DIR" -B "$build_dir" \
            -DCMAKE_BUILD_TYPE="$build_type" \
            ${EXTRA_CMAKE_ARGS[@]+"${EXTRA_CMAKE_ARGS[@]}"}
    fi

    local build_args=(--build "$build_dir")
    if [[ "$CLEAN" -eq 1 ]]; then
        build_args+=(--clean-first)
    fi
    cmake "${build_args[@]}"

    local exe="$build_dir/src/3D-Viewer"
    if [[ "$OS" == "Darwin" && "$build_type" != "Debug" ]]; then
        exe="$build_dir/src/3D-Viewer.app/Contents/MacOS/3D-Viewer"
        echo "Built: $build_dir/src/3D-Viewer.app"
    else
        echo "Built: $exe"
    fi

    if [[ "$RUN_CHECK" -eq 1 ]]; then
        echo "Running model checks ($build_type)..."
        (cd "$SCRIPT_DIR" && "$exe" --check models)
    fi
}

case "$CONFIG" in
    all)
        build_config Debug
        build_config Release
        ;;
    debug)
        build_config Debug
        ;;
    release)
        build_config Release
        ;;
esac

echo ""
echo "Done."
