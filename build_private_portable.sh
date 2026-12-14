
#!/usr/bin/env bash
set -Eeuo pipefail

# ============================================================
# scrcpy - Private Portable Windows Build
# ============================================================

# -------------------- Default configuration -----------------

# Build directory
BUILD_DIR="build-mingw64-private-portable-v2"

# Distribution directory
DIST_DIR="dist-mingw64-private-portable-v2"

# Existing working distribution used as the package template
BASE_DIST_DIR="dist-mingw64-private-portable"

# Private dependency installation
PREFIX="app/deps/work/install/win64-cross-shared"

# Prebuilt Android server
SERVER_PATH="prebuilt/scrcpy-win64-v5.0.1/scrcpy-server"

# Build configuration
BUILD_TYPE="release"
JOBS=""

# -------------------- Parse arguments ------------------------

usage() {
    cat <<EOF
Usage:
  ./build_private_portable.sh [options]

Options:
  --build-dir DIR       Meson build directory
  --dist-dir DIR        Portable distribution directory
  --base-dist DIR       Existing distribution to use as template
  --prefix DIR          Private dependency installation directory
  --server FILE         Prebuilt Android server
  --build-type TYPE     release, debug, debugoptimized, or minsize
  --jobs N              Number of parallel compilation jobs
  -h, --help            Show this help

Examples:

  # Use all defaults
  ./build_private_portable.sh

  # Create another independent build
  ./build_private_portable.sh \\
      --build-dir build-mingw64-private-portable-v3 \\
      --dist-dir dist-mingw64-private-portable-v3

  # Specify a different server
  ./build_private_portable.sh \\
      --server prebuilt/my-server/scrcpy-server

EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir)
            BUILD_DIR="$2"; shift 2 ;;
        --dist-dir)
            DIST_DIR="$2"; shift 2 ;;
        --base-dist)
            BASE_DIST_DIR="$2"; shift 2 ;;
        --prefix)
            PREFIX="$2"; shift 2 ;;
        --server)
            SERVER_PATH="$2"; shift 2 ;;
        --build-type)
            BUILD_TYPE="$2"; shift 2 ;;
        --jobs)
            JOBS="$2"; shift 2 ;;
        -h|--help)
            usage
            exit 0 ;;
        *)
            echo "ERROR: Unknown option: $1"
            usage
            exit 1 ;;
    esac
done

# -------------------- Repository paths ----------------------

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT_DIR"

# Convert relative paths to absolute paths
absolute_path() {
    if [[ "$1" = /* || "$1" =~ ^[A-Za-z]:[/\\] ]]; then
        printf '%s\n' "$1"
    else
        printf '%s/%s\n' "$ROOT_DIR" "$1"
    fi
}

BUILD_DIR="$(absolute_path "$BUILD_DIR")"
DIST_DIR="$(absolute_path "$DIST_DIR")"
BASE_DIST_DIR="$(absolute_path "$BASE_DIST_DIR")"
PREFIX="$(absolute_path "$PREFIX")"
SERVER_FILE="$(absolute_path "$SERVER_PATH")"

# -------------------- Display configuration -----------------

echo
echo "============================================================"
echo " scrcpy Private Portable Build"
echo "============================================================"
echo
echo "Repository : $ROOT_DIR"
echo "Build dir  : $BUILD_DIR"
echo "Dist dir   : $DIST_DIR"
echo "Base dist  : $BASE_DIST_DIR"
echo "Prefix     : $PREFIX"
echo "Server     : $SERVER_PATH"
echo "Build type : $BUILD_TYPE"
echo "============================================================"
echo

# -------------------- Validate inputs -----------------------

for tool in meson ninja pkg-config; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "ERROR: Required tool not found: $tool"
        exit 1
    fi
done

if [[ ! -d "$PREFIX" ]]; then
    echo "ERROR: Private dependency prefix not found:"
    echo "$PREFIX"
    exit 1
fi

if [[ ! -f "$SERVER_FILE" ]]; then
    echo "ERROR: Prebuilt server not found:"
    echo "$SERVER_FILE"
    exit 1
fi

# Meson expects a source-relative path for the prebuilt server.
SERVER_PATH="$(realpath --relative-to="$ROOT_DIR" "$SERVER_FILE")"
SERVER_PATH="./${SERVER_PATH#./}"

if [[ ! -d "$BASE_DIST_DIR" ]]; then
    echo "ERROR: Base distribution not found:"
    echo "$BASE_DIST_DIR"
    exit 1
fi

if [[ "$BUILD_DIR" == "$DIST_DIR" ]]; then
    echo "ERROR: Build and distribution directories must differ."
    exit 1
fi

# -------------------- Environment ---------------------------

export PATH="/mingw64/bin:/usr/bin:$PATH"
export PKG_CONFIG_PATH=
export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig"

# -------------------- Meson configuration -------------------

if [[ -f "$BUILD_DIR/meson-private/coredata.dat" ]]; then
    echo "=== Existing Meson build detected ==="
    echo "Reusing: $BUILD_DIR"
else
    if [[ -e "$BUILD_DIR" ]]; then
        echo "ERROR: Directory exists but is not a configured Meson build:"
        echo "$BUILD_DIR"
        echo "Choose another directory or configure it manually."
        exit 1
    fi

    echo "=== Configuring new Meson build ==="

    meson setup "$BUILD_DIR" \
        --buildtype="$BUILD_TYPE" \
        -Dcompile_app=true \
        -Dcompile_server=true \
        -Dprebuilt_server="$SERVER_PATH" \
        -Dportable=true \
        -Dstatic=false \
        -Dd3d11va=true \
        -Dusb=true \
        -Dv4l2=false \
        -Dvaapi=false \
        -Dvideotoolbox=false
fi

# -------------------- Compile -------------------------------

echo
echo "=== Compiling scrcpy ==="

COMPILE_ARGS=(-C "$BUILD_DIR")

if [[ -n "$JOBS" ]]; then
    COMPILE_ARGS+=( -j "$JOBS" )
fi

meson compile "${COMPILE_ARGS[@]}"

NEW_EXE="$BUILD_DIR/app/scrcpy.exe"

if [[ ! -f "$NEW_EXE" ]]; then
    echo "ERROR: Compilation completed but executable was not found:"
    echo "$NEW_EXE"
    exit 1
fi

# -------------------- Prepare distribution ------------------

echo
echo "=== Preparing distribution ==="

if [[ ! -d "$DIST_DIR" ]]; then
    echo "Creating distribution from template:"
    echo "$BASE_DIST_DIR"

    mkdir -p "$DIST_DIR"
    cp -a "$BASE_DIST_DIR/." "$DIST_DIR/"
else
    echo "Existing distribution detected."
    echo "Only scrcpy.exe will be updated."
fi

# Always update the executable last, so the old executable
# from the template can never overwrite the newly compiled one.
cp "$NEW_EXE" "$DIST_DIR/scrcpy.exe"

# -------------------- Verify --------------------------------

echo
echo "=== Verifying executable ==="

env PATH="/c/Windows/System32:/c/Windows" \
    "$DIST_DIR/scrcpy.exe" --version

echo
echo "============================================================"
echo " BUILD SUCCESSFUL"
echo "============================================================"
echo
echo "Build directory : $BUILD_DIR"
echo "Distribution    : $DIST_DIR"
echo
ls -lh "$DIST_DIR/scrcpy.exe"
echo
echo "The previous builds and distributions were not modified."
echo "============================================================"
