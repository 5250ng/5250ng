#!/usr/bin/env bash
set -euo pipefail

qt_bin="$1"
work_dir="$2"
architectures="$3"
min_version="$4"
plugins_dir="$5"
resources_dir="$(cd "$6" && pwd)"

qt_version="$("$qt_bin/qtpaths" --qt-version)"
qt_archive="qtbase-everywhere-src-$qt_version.tar.xz"
qt_url="https://download.qt.io/archive/qt/${qt_version%.*}/$qt_version/submodules/$qt_archive"
odbc_version=2.3.14
odbc_archive="unixODBC-$odbc_version.tar.gz"
odbc_sha256=4e2814de3e01fc30b0b9f75e83bb5aba91ab0384ee951286504bb70205524771
odbc_prefix="$work_dir/unixodbc"
jobs="$(sysctl -n hw.ncpu)"

mkdir -p "$work_dir" "$plugins_dir"
cd "$work_dir"
curl -fsSL --retry 2 -o "$qt_archive" "$qt_url"
qt_sha256="$(curl -fsSL --retry 2 "$qt_url.sha256" | awk 'NR == 1 {print $1}')"
printf '%s  %s\n' "$qt_sha256" "$qt_archive" | shasum -a 256 -c -
tar -xf "$qt_archive"

curl -fsSL --retry 2 -o "$odbc_archive" "https://www.unixodbc.org/$odbc_archive"
printf '%s  %s\n' "$odbc_sha256" "$odbc_archive" | shasum -a 256 -c -
tar -xf "$odbc_archive"

# Build the driver manager for the same architectures and minimum macOS
# version as the app. Use its bundled libltdl to avoid a Homebrew dependency.
arch_flags=""
for architecture in $architectures; do
    arch_flags+=" -arch $architecture"
done
odbc_config_dir="/usr/local/etc"
if [[ "$(uname -m)" == arm64 ]]; then
    odbc_config_dir="/opt/homebrew/etc"
fi

(
    cd "unixODBC-$odbc_version"
    export MACOSX_DEPLOYMENT_TARGET="$min_version"
    export CFLAGS="${CFLAGS:--O2}$arch_flags" LDFLAGS="${LDFLAGS:-}$arch_flags"
    ./configure --prefix="$odbc_prefix" --sysconfdir="$odbc_config_dir" \
        --disable-gui --disable-drivers --without-readline --with-included-ltdl --disable-static
    make -j "$jobs"
    make install DESTDIR="$work_dir/stage"
)
mkdir -p "$odbc_prefix"
cp -RP "$work_dir/stage$odbc_prefix/." "$odbc_prefix/"

"$qt_bin/qt-cmake" -S "qtbase-everywhere-src-$qt_version/src/plugins/sqldrivers" -B qt-odbc-build \
    -DCMAKE_BUILD_TYPE=Release "-DCMAKE_OSX_ARCHITECTURES=${architectures// /;}" \
    "-DCMAKE_OSX_DEPLOYMENT_TARGET=$min_version" -DFEATURE_sql_odbc=ON \
    "-DODBC_INCLUDE_DIR=$odbc_prefix/include" "-DODBC_LIBRARY=$odbc_prefix/lib/libodbc.dylib"
cmake --build qt-odbc-build --target QODBCDriverPlugin --parallel "$jobs"
plugin="$(find qt-odbc-build -name libqsqlodbc.dylib -type f -print -quit)"
if [[ -z "$plugin" ]]; then
    echo "error: Qt's QODBC build did not produce libqsqlodbc.dylib" >&2
    exit 1
fi
cp "$plugin" "$plugins_dir/libqsqlodbc.dylib"
cp "unixODBC-$odbc_version/COPYING" "$resources_dir/unixODBC-LICENSE.txt"
cp "unixODBC-$odbc_version/libltdl/COPYING.LIB" "$resources_dir/libltdl-LICENSE.txt"
