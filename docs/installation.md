# Installation and source builds

Download the package for your operating system and architecture from the
[latest release](https://github.com/5250ng/5250ng/releases/latest).

## Install a release

### Linux

Linux release archives target Ubuntu 24.04 LTS on x64 and arm64. On Ubuntu
24.04, install the runtime dependencies, then extract the archive and run
the included `5250ng` binary.

```bash
sudo apt install libicu74 libssl3t64 libgssapi-krb5-2 libqt6network6t64 \
  libqt6printsupport6t64 libqt6sql6t64 libqt6concurrent6t64 libqt6svg6 \
  libqt6multimedia6 libqt6serialport6 qt6-qpa-plugins
```

The v1.3.0 Linux x64 archive requires newer ICU and Qt libraries. If that
archive fails to start on Ubuntu 24.04, follow the source build below.

### macOS

Open the DMG for your Mac (`arm64` for Apple Silicon or `x64` for Intel) and
drag **5250ng** to **Applications**. The deployment baseline is macOS 13 Ventura.

If macOS blocks an unnotarized build, try opening it once, then go to
**System Settings → Privacy & Security**, choose **Open Anyway**, and confirm.

### Windows

Run the x64 setup executable, or extract the x64 ZIP and run `5250ng.exe`
from the extracted folder.

## Build from source

Clone the repository with its submodules before following the steps for
your platform.

```bash
git clone --recurse-submodules https://github.com/5250ng/5250ng.git
cd 5250ng
```

The build uses C++17, Qt 6, CMake, and OpenSSL. TLS connections also
require a working Qt Network SSL backend at runtime.

### Linux (Ubuntu 24.04)

```bash
sudo apt install build-essential cmake qt6-base-dev qt6-base-dev-tools qt6-svg-dev \
  qt6-multimedia-dev qt6-serialport-dev libgl1-mesa-dev libicu-dev libssl-dev \
  libkrb5-dev pkg-config libxkbcommon-dev libxkbcommon-x11-0
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/bin/5250ng
```

### macOS

```bash
brew install qt@6 cmake openssl@3
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$(brew --prefix qt@6);$(brew --prefix openssl@3)"
cmake --build build
open build/bin/5250ng.app
```

Run `make package-macos` to build a drag-to-Applications installer at
`dist/5250ng-macos-$(uname -m).dmg`. The packaging script bundles Qt
frameworks and plugins, checks library paths, and signs the app ad hoc
for local use. The DMG layout lives in
[`resources/macos/dmg/`](../resources/macos/dmg/) and its artwork can be
regenerated with [`scripts/generate_dmg_background.py`](../scripts/generate_dmg_background.py).

### Windows

Install [Qt 6](https://www.qt.io/download-qt-installer) with a MinGW or
MSVC 2022 kit, Qt Multimedia, Qt Serial Port, CMake, and Ninja. For MSVC,
install Visual Studio C++ Build Tools. Install a Win64 OpenSSL distribution
with development headers.

```cmd
build.bat release
```

The script looks for Qt, CMake, Ninja, and the compiler in common
installation paths. Run `build.bat help` for the available options,
including `test`, `clean`, and `package`.

For a manual CMake build with MinGW, put the kit's CMake, Ninja, and MinGW
`bin` directories on `PATH`. Adjust the Qt and OpenSSL paths to match your
installation. If your OpenSSL installation uses MSVC import libraries,
use `build.bat` to build MinGW-compatible import libraries.

```cmd
cmake -G Ninja -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/Qt/6.10.2/mingw_64 -DOPENSSL_ROOT_DIR=C:/OpenSSL-Win64
cmake --build build
build\bin\5250ng.exe
```

## Signed and notarized macOS releases

The [release workflow](../.github/workflows/release.yml) builds Intel and
Apple Silicon DMGs. To enable Developer ID signing and notarization,
configure these GitHub Actions secrets.

| Secret | Value |
| --- | --- |
| `MACOS_CERTIFICATE_P12` | Base64-encoded Developer ID Application `.p12` |
| `MACOS_CERTIFICATE_PASSWORD` | Password for the `.p12` file |
| `MACOS_NOTARY_KEY_P8` | Base64-encoded App Store Connect API `.p8` key |
| `MACOS_NOTARY_KEY_ID` | App Store Connect API key ID |
| `MACOS_NOTARY_ISSUER_ID` | App Store Connect issuer ID |

Without these secrets, the workflow produces ad-hoc-signed DMGs. macOS
may require users to approve them on first launch.
