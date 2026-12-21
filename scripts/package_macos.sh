#!/usr/bin/env bash

set -euo pipefail

usage() {
    echo "Usage: $0 <path-to-5250ng.app> <output.dmg>" >&2
    echo >&2
    echo "Optional environment variables:" >&2
    echo "  MACOS_SIGNING_IDENTITY  Developer ID Application identity" >&2
    echo "  MACOS_NOTARY_KEY        Path to an App Store Connect API .p8 key" >&2
    echo "  MACOS_NOTARY_KEY_ID     App Store Connect API key ID" >&2
    echo "  MACOS_NOTARY_ISSUER_ID  App Store Connect issuer ID" >&2
    echo "  MACOS_EXPECTED_ARCH     Required executable arch (arm64 or x86_64)" >&2
    echo "  MACOS_EXPECTED_MIN_VERSION  Required deployment target (for example 13.0)" >&2
    echo "  DMGBUILD_PYTHON         Python interpreter with dmgbuild installed (default: python3)" >&2
}

if [[ $# -ne 2 ]]; then
    usage
    exit 2
fi

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "error: macOS packages must be created on macOS" >&2
    exit 1
fi

app_path="$1"
output_dmg="$2"
app_name="$(basename "$app_path")"
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
dmg_resources="$repo_root/resources/macos/dmg"
dmgbuild_python="${DMGBUILD_PYTHON:-python3}"

if [[ ! -d "$app_path" || ! -x "$app_path/Contents/MacOS/5250ng" ]]; then
    echo "error: $app_path is not a built 5250ng application bundle" >&2
    exit 1
fi

if ! "$dmgbuild_python" -c 'import dmgbuild, ds_store' >/dev/null 2>&1; then
    echo "error: dmgbuild is not installed for $dmgbuild_python" >&2
    echo "       install it with: $dmgbuild_python -m pip install dmgbuild" >&2
    exit 1
fi

if [[ -n "${MACOS_EXPECTED_ARCH:-}" ]]; then
    if ! lipo "$app_path/Contents/MacOS/5250ng" \
        -verify_arch "$MACOS_EXPECTED_ARCH"; then
        echo "error: application does not contain $MACOS_EXPECTED_ARCH code" >&2
        lipo -archs "$app_path/Contents/MacOS/5250ng" >&2 || true
        exit 1
    fi
fi

deployment_version() {
    otool -l "$1" | awk '/LC_BUILD_VERSION/{build=1} build && /minos/ && !version {version=$2} END {print version}'
}
minimum_version="$(deployment_version "$app_path/Contents/MacOS/5250ng")"
if [[ -z "$minimum_version" ]]; then
    echo "error: could not read the app's macOS deployment target" >&2
    exit 1
fi
if [[ -n "${MACOS_EXPECTED_MIN_VERSION:-}" && "$minimum_version" != "$MACOS_EXPECTED_MIN_VERSION" ]]; then
    echo "error: expected macOS deployment target $MACOS_EXPECTED_MIN_VERSION, found $minimum_version" >&2
    exit 1
fi

macdeployqt_bin="${MACDEPLOYQT:-$(command -v macdeployqt || true)}"
if [[ -z "$macdeployqt_bin" ]] && command -v brew >/dev/null 2>&1; then
    homebrew_macdeployqt="$(brew --prefix qt@6 2>/dev/null || true)/bin/macdeployqt"
    if [[ -x "$homebrew_macdeployqt" ]]; then
        macdeployqt_bin="$homebrew_macdeployqt"
    fi
fi
if [[ -z "$macdeployqt_bin" ]]; then
    echo "error: macdeployqt was not found; add the Qt bin directory to PATH" >&2
    exit 1
fi

mkdir -p "$(dirname "$output_dmg")"

package_dir="$(mktemp -d "${TMPDIR:-/tmp}/5250ng-package.XXXXXX")"
mount_dir="$package_dir/mount"
dmg_mounted=false
cleanup() {
    if [[ "$dmg_mounted" == true ]]; then
        hdiutil detach "$mount_dir" >/dev/null 2>&1 || return
    fi
    rm -rf -- "${package_dir:?}"
}
trap cleanup EXIT

# Override only the deployment tool's plugin directory. Keep the Qt SDK
# untouched and let macdeployqt select non-SQL plugins as usual.
qt_bin="$(cd "$(dirname "$macdeployqt_bin")" && pwd)"
qt_prefix="$("$qt_bin/qtpaths" --query QT_INSTALL_PREFIX)"
qt_libs="$("$qt_bin/qtpaths" --query QT_INSTALL_LIBS)"
qt_plugins="$("$qt_bin/qtpaths" --query QT_INSTALL_PLUGINS)"
deploy_bin="$package_dir/bin"
deploy_plugins="$package_dir/plugins"
mkdir -p "$deploy_bin" "$deploy_plugins/sqldrivers"
cp "$macdeployqt_bin" "$deploy_bin/macdeployqt"
cp "$qt_bin/qtpaths" "$deploy_bin/qtpaths"
ln -s "$qt_libs" "$package_dir/lib"
printf '[Paths]\nPrefix = %s\nLibraries = %s\nPlugins = %s\n' \
    "$qt_prefix" "$qt_libs" "$deploy_plugins" > "$deploy_bin/qt.conf"
if [[ "$("$deploy_bin/qtpaths" --query QT_INSTALL_PLUGINS)" != "$deploy_plugins" ]]; then
    echo "error: Qt deployment tools did not use the staged plugin directory" >&2
    exit 1
fi
for plugin_group in "$qt_plugins"/*; do
    if [[ -d "$plugin_group" && "${plugin_group##*/}" != sqldrivers ]]; then
        ln -s "$plugin_group" "$deploy_plugins/${plugin_group##*/}"
    fi
done
if [[ -f "$qt_plugins/sqldrivers/libqsqlite.dylib" ]]; then
    cp "$qt_plugins/sqldrivers/libqsqlite.dylib" "$deploy_plugins/sqldrivers/"
fi

mkdir -p "$app_path/Contents/Resources"
architectures="$(lipo -archs "$app_path/Contents/MacOS/5250ng")"
bash "$repo_root/scripts/build_macos_odbc.sh" "$qt_bin" "$package_dir/odbc-build" \
    "$architectures" "$minimum_version" \
    "$deploy_plugins/sqldrivers" "$app_path/Contents/Resources"
rm -rf -- "$app_path/Contents/PlugIns/sqldrivers"

echo "Deploying Qt frameworks and plugins into $app_path"
# macdeployqt selects Cocoa by default. Include the headless platform and
# pass it to macdeployqt so it can rewrite library paths and sign the plugin.
offscreen_path="$app_path/Contents/PlugIns/platforms/libqoffscreen.dylib"
mkdir -p "$(dirname "$offscreen_path")"
cp "$qt_plugins/platforms/libqoffscreen.dylib" "$offscreen_path"
deploy_options=(-always-overwrite -verbose=1 "-executable=$offscreen_path")
if [[ -n "${MACOS_SIGNING_IDENTITY:-}" ]]; then
    echo "Signing the application with $MACOS_SIGNING_IDENTITY"
    deploy_options+=("-sign-for-notarization=$MACOS_SIGNING_IDENTITY")
else
    echo "No Developer ID identity supplied; applying an ad-hoc signature"
    deploy_options+=("-codesign=-")
fi
"$deploy_bin/macdeployqt" "$app_path" "${deploy_options[@]}"

plutil -lint "$app_path/Contents/Info.plist"
codesign --verify --deep --strict --verbose=2 "$app_path"

echo "Checking the bundle for non-system absolute library dependencies"
while IFS= read -r -d '' candidate; do
    if ! file -b "$candidate" | grep -q 'Mach-O'; then
        continue
    fi

    if otool -L "$candidate" | grep -q '/AGL.framework/'; then
        echo "error: obsolete AGL framework dependency found in $candidate" >&2
        exit 1
    fi

    invalid_dependencies="$({ otool -L "$candidate" || true; } \
        | tail -n +2 \
        | awk '{print $1}' \
        | grep -E '^/' \
        | grep -Ev '^(/System/Library/|/usr/lib/)' || true)"
    if [[ -n "$invalid_dependencies" ]]; then
        echo "error: $candidate contains non-portable dependencies:" >&2
        echo "$invalid_dependencies" >&2
        exit 1
    fi
done < <(find "$app_path" -type f -print0)

echo "Loading the packaged Qt ODBC driver"
odbc_plugin="$app_path/Contents/PlugIns/sqldrivers/libqsqlodbc.dylib"
odbc_library="$app_path/Contents/Frameworks/libodbc.2.dylib"
for architecture in $architectures; do
    lipo "$odbc_plugin" -verify_arch "$architecture"
    lipo "$odbc_library" -verify_arch "$architecture"
done
if [[ "$(deployment_version "$odbc_plugin")" != "$minimum_version" ||
      "$(deployment_version "$odbc_library")" != "$minimum_version" ]]; then
    echo "error: Qt ODBC and unixODBC must match the app's macOS deployment target" >&2
    exit 1
fi
if ! otool -L "$odbc_plugin" | awk 'NR > 1 {print $1}' | grep -Eq '^@.*/libodbc\.2\.dylib$'; then
    echo "error: the packaged Qt ODBC driver does not link to the bundled unixODBC library" >&2
    exit 1
fi
"$dmgbuild_python" - "$odbc_plugin" <<'PY'
import ctypes
import os
import sys

ctypes.CDLL(os.path.abspath(sys.argv[1]), mode=os.RTLD_NOW)
PY

echo "Running packaged application smoke test"
version_output="$("$app_path/Contents/MacOS/5250ng" --version 2>&1)"
if [[ "$version_output" != *"5250ng"* ]]; then
    echo "error: packaged application did not report its version" >&2
    echo "$version_output" >&2
    exit 1
fi

headless_version="$("$app_path/Contents/MacOS/5250ng" --headless --version 2>&1)"
if [[ "$headless_version" != *"5250ng"* ]]; then
    echo "error: packaged application could not start headless" >&2
    echo "$headless_version" >&2
    exit 1
fi

mkdir -p "$mount_dir"

# dmgbuild writes the drag-to-Applications Finder layout (background, icon
# positions and size) directly into .DS_Store, so it works without a
# logged-in Finder session on CI runners.
volume_icon="$app_path/Contents/Resources/5250ng.icns"
dmgbuild_args=(
    -s "$dmg_resources/dmg_settings.py"
    -D "app=$app_path"
    -D "background=$dmg_resources/background.png"
)
if [[ -f "$volume_icon" ]]; then
    dmgbuild_args+=(-D "icon=$volume_icon")
else
    echo "warning: $volume_icon not found; using the default volume icon" >&2
fi

echo "Creating $output_dmg"
rm -f -- "$output_dmg"
"$dmgbuild_python" -m dmgbuild "${dmgbuild_args[@]}" "5250ng" "$output_dmg"
hdiutil verify "$output_dmg"

echo "Verifying the application inside the final disk image"
hdiutil attach -nobrowse -readonly -mountpoint "$mount_dir" "$output_dmg" >/dev/null
dmg_mounted=true
packaged_app="$mount_dir/$app_name"
test -L "$mount_dir/Applications"
"$dmgbuild_python" "$repo_root/scripts/verify_dmg_layout.py" \
    "$dmg_resources/dmg_settings.py" "$mount_dir" "$app_name"
test -L "$packaged_app/Contents/Frameworks/QtCore.framework/Versions/Current"
if [[ -n "${MACOS_EXPECTED_ARCH:-}" ]]; then
    lipo "$packaged_app/Contents/MacOS/5250ng" \
        -verify_arch "$MACOS_EXPECTED_ARCH"
fi
codesign --verify --deep --strict --verbose=2 "$packaged_app"
"$packaged_app/Contents/MacOS/5250ng" --version
hdiutil detach "$mount_dir" >/dev/null
dmg_mounted=false

if [[ -n "${MACOS_SIGNING_IDENTITY:-}" ]]; then
    codesign --force --timestamp --sign "$MACOS_SIGNING_IDENTITY" "$output_dmg"
    codesign --verify --verbose=2 "$output_dmg"
fi

notary_values=(
    "${MACOS_NOTARY_KEY:-}"
    "${MACOS_NOTARY_KEY_ID:-}"
    "${MACOS_NOTARY_ISSUER_ID:-}"
)
notary_value_count=0
for value in "${notary_values[@]}"; do
    [[ -n "$value" ]] && ((notary_value_count += 1))
done

if [[ $notary_value_count -ne 0 && $notary_value_count -ne 3 ]]; then
    echo "error: all three MACOS_NOTARY_* values are required for notarization" >&2
    exit 1
fi

if [[ $notary_value_count -eq 3 ]]; then
    if [[ -z "${MACOS_SIGNING_IDENTITY:-}" ]]; then
        echo "error: notarization requires a Developer ID signature" >&2
        exit 1
    fi
    if [[ ! -f "$MACOS_NOTARY_KEY" ]]; then
        echo "error: notarization key not found: $MACOS_NOTARY_KEY" >&2
        exit 1
    fi

    echo "Submitting the disk image to Apple's notary service"
    xcrun notarytool submit "$output_dmg" \
        --key "$MACOS_NOTARY_KEY" \
        --key-id "$MACOS_NOTARY_KEY_ID" \
        --issuer "$MACOS_NOTARY_ISSUER_ID" \
        --wait
    xcrun stapler staple "$output_dmg"
    xcrun stapler validate "$output_dmg"
    spctl --assess --type open --context context:primary-signature \
        --verbose=2 "$output_dmg"
else
    echo "Notarization credentials were not supplied; the DMG is not notarized"
fi

echo "Created macOS installer: $output_dmg"
