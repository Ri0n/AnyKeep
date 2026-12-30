# AnyKeep

[![CI](https://github.com/Ri0n/AnyKeep/actions/workflows/ci.yml/badge.svg?branch=master&event=push)](https://github.com/Ri0n/AnyKeep/actions/workflows/ci.yml)

AnyKeep is an open-source, cross-platform note-taking application built with
Qt. Keep notes locally, organize them in folders, attach files, or synchronize
them across your own devices using Nextcloud Notes or XMPP.

## Features

- Markdown-based rich-text editing with lists, tables, code blocks, images, audio, video, and file attachments.
- Quick note search, folders, tags, favorites, and archives.
- A media gallery and tools for managing attachment storage.
- Portable backup and restore of notes, folders, and attachments, including optional password-protected ZIP archives.
- Local PTF storage, Tomboy/Gnote compatibility on desktop, and [Nextcloud Notes](plugins/nextcloud/README.md) storage.
- [Encrypted XMPP Private Notes](plugins/xmpppubsub/README.md) with note and media synchronization between your own devices.
- Desktop integration, quick note creation from the system tray or selected text, printing, and spell checking where supported.
- Desktop and touch-friendly Android interfaces.

## Downloads and installation

Visit [anykeep.net](https://anykeep.net) or the [latest GitHub release](https://github.com/Ri0n/AnyKeep/releases/latest)
for stable downloads.

### Ubuntu 24.04 and 26.04

Install AnyKeep from its APT repository. The [AnyKeep PPA](https://launchpad.net/~rion4ik/+archive/ubuntu/anykeep)
uses QCA and Iris packages from the [Psi+ libraries PPA](https://launchpad.net/~psi-plus/+archive/ubuntu/libs),
so enable both repositories:

```bash
sudo add-apt-repository ppa:psi-plus/libs
sudo add-apt-repository ppa:rion4ik/anykeep
sudo apt update
sudo apt install anykeep
```

Once published, new stable versions can be installed through normal APT updates.
These PPAs are for Ubuntu; on Debian, use the Debian release packages instead.

### Other platforms

- **Debian 13:** DEB package archive; check the release notes for required dependencies.
- **Windows:** MSI and interactive EXE installer; MSIX is also available in the release assets.
- **macOS:** DMG disk images for Intel and Apple Silicon.
- **Android:** APKs for arm64-v8a and x86_64 (Android 9 or newer).

## Screenshots

![AnyKeep desktop workflow – note windows, tray search, and a sticky note](https://www.anykeep.net/assets/desktop-workflow-cover.png)

![A structured AnyKeep note with audio, a checklist, a table, a quote, and code](https://www.anykeep.net/assets/morning-desk.png)

## Building

AnyKeep requires:

- a C++20 compiler;
- CMake 3.25 or newer;
- Python 3 for build-time generation of dynamic plugin metadata;
- Qt 6.4 or newer for desktop, Qt 6.11 or newer for Android, with Core, Gui, Network, Qml, Quick, QuickControls2, and Svg;
- Qt Widgets, PrintSupport, and QuickWidgets for desktop; Qt XML for XMPP and Android;
- [QCA 3 (Qt Cryptographic Architecture)](https://psi-im.github.io/qca/) built for Qt 6, preferred; installed QCA 2 remains a temporary compatibility option;
- QtKeychain built for Qt 6;
- libarchive for portable backups.

Qt API baselines and the toolchain and dependency versions used by CI are
recorded in [`dependencies.lock.json`](dependencies.lock.json). The default
Linux configuration also uses Qt DBus. Qt Test is required when configuring
with `BUILD_TESTING=ON` (the default).

Additional dependencies enable features and plugins:

- Qt Multimedia for audio recording and media playback;
- Xlib development files for `baseintegration` and other direct X11 support when `ANYKEEP_ENABLE_X11=ON` (the default on Linux);
- Hunspell for spell checking;
- ECM, KDE Frameworks 6 (Config, CoreAddons, GlobalAccel, Notifications, and WindowSystem), and Plasma 6 development files for KDE integration;
- [Iris](https://github.com/psi-im/iris) with JDNS support for XMPP Private Notes (the default XMPP backend). On desktop Linux, use installed Iris and QCA packages with matching QCA ABIs and the QCA Cyrus SASL provider and system SASL mechanisms (`libsasl2-modules` on Debian/Ubuntu).

Iris can also be built from the pinned sources using `ANYKEEP_BUILD_BUNDLED_IRIS=ON`
(the default on Android, Windows, and macOS). Alternatively, select
`ANYKEEP_XMPP_BACKEND=QXMPP` to use QXmpp 1.11 or newer with OMEMO and QCoro.
The optional bundled QXmpp fallback also requires OpenSSL 3 and `libomemo-c`.
See the [XMPP plugin build instructions](plugins/xmpppubsub/README.md).

On Plasma 5 systems, use an X11 session with `baseintegration`. The native KDE
integration targets Qt 6, KDE Frameworks 6, and Plasma 6; Qt 5/KF5 builds are
not supported.

Configure and build AnyKeep with:

```bash
git clone --recursive https://github.com/Ri0n/AnyKeep.git
cd AnyKeep
cmake -S . -B build
cmake --build build -j
cmake --install build
```

The install step is optional. Its default prefix is normally `/usr/local`;
set another one during configuration with `-DCMAKE_INSTALL_PREFIX=/path/to/prefix`.

For the Qt Quick Android application and Qt Creator kit setup, see
[Android build](docs/android-build.md). For automated builds, packaging, and
release validation, see [Continuous integration](docs/continuous-integration.md).

To list AnyKeep-specific configuration options after configuring the build
directory, run:

```bash
cmake -LA -N build | grep ANYKEEP
```

The principal options are:

- `ANYKEEP_DEVEL` — use development resource and plugin search paths;
- `ANYKEEP_ENABLE_X11` — build components which access X11 directly;
- `ANYKEEP_BUILD_MOBILE` — build the Qt Quick mobile application (automatic on Android);
- `ANYKEEP_USE_CONAN` — resolve dependencies with Conan 2 during configuration (enabled by default on Windows and Android);
- `ANYKEEP_XMPP_BACKEND` — select `IRIS` (default) or `QXMPP`;
- `ANYKEEP_BUILD_BUNDLED_IRIS` and `ANYKEEP_BUILD_BUNDLED_QXMPP` — enable the respective bundled fallback;
- `ANYKEEP_PLUGIN_ENABLE_<name>` — `AUTO` (default: detect platform and dependencies on each configure), `ON` (require the plugin and fail when prerequisites are absent), or `OFF` (skip the plugin and its dependency probes). AUTO is preserved in the CMake cache across reconfiguration.

### Building Debian and Ubuntu packages

Native release packages use distribution-specific profiles:
`sdk-ubuntu-24.04`, `sdk-ubuntu-26.04`, and `sdk-debian-13`.
Build on the matching distribution with the profile's build dependencies installed:

```bash
packaging/build-deb sdk-ubuntu-24.04 -us -uc
```

See [packaging documentation](packaging/README.md) for source packages, other
profiles, and PPA publishing. The legacy RPM helper still targets Qt 5 and
is not part of the current Qt 6 release packaging.

### Building on Microsoft Windows

Install Conan 2, CMake, and Ninja and make them available in `PATH`.
Select a Qt 6 MSVC kit in Qt Creator (or configure CMake directly).
AnyKeep's CMake configuration invokes Conan automatically; no separate Qt
Creator Conan plugin is required.

Windows QCA3 uses WinCrypto (CNG/Schannel), WinGSS and Cyrus SASL. The source
fallback builds Cyrus SASL with the matching MSVC runtime and embedded
PLAIN/SCRAM mechanisms; `ANYKEEP_CYRUS_SASL_ROOT` can select an existing SDK.
WinCrypto is preferred even when a prebuilt QCA SDK also ships OpenSSL.
Windows builds with Iris do not request OpenSSL from Conan, and their SDK
runtime packaging includes only QCA and the three native/SASL providers.
Android and macOS build and package `qca-ossl` and `qca-cyrus-sasl`. Their QCA
source builds use the same pinned static Cyrus SASL bundles as upstream QCA;
the version and archive checksums are recorded in `dependencies.lock.json`.
`ANYKEEP_CYRUS_SASL_ROOT` can select a matching static SDK on these platforms.
Desktop Linux requires installed QCA with its Cyrus SASL provider and system
SASL mechanisms (`libsasl2-modules` on Debian/Ubuntu); bundled QCA is rejected.
Iris requires JDNS support and the minimum version specified in
`dependencies.lock.json`. Bundled Iris enables JDNS explicitly, including in
build trees that previously cached it off.

#### Creating Windows packages

To build the MSI/interactive EXE installer, `wix.exe` from WiX Toolset must be
available. The Microsoft Store MSIX target additionally uses `MakeAppx.exe`
from the Windows SDK.

After a Release build:

1. build `package` for the canonical `AnyKeep.msi`;
2. build `burn_installer` for `AnyKeep.Installer-<version>.exe`;
3. after reserving the Store product name, configure the exact Partner Center
   identity values `ANYKEEP_MSIX_IDENTITY_NAME`, `ANYKEEP_MSIX_PUBLISHER`, and
   `ANYKEEP_MSIX_PUBLISHER_DISPLAY_NAME`, then build `msix_package`.

All three targets create the runtime-only install tree themselves; do not use
the generic `cmake install` deployment step as an installer substitute. The
MSIX launches `anykeep.exe` directly and lets Microsoft Store manage updates.

## Internationalization

Translations are maintained on [Transifex](https://app.transifex.com/rion/anykeep).

Refresh all Qt TS catalogs (desktop, Android and Plasma) with
`./admin/update-translations.sh`; see [translation maintenance](admin/README.md#updating-qt-translation-catalogs).

## Architecture documentation

- [Media storage, encrypted local blobs, drafts, and remote caches](docs/media-storage-architecture.md)
- [QML editor Markdown compatibility](docs/markdown-support.md)
- [Portable backup format](docs/portable-backup-format.md)
- [Windows update architecture](docs/windows-update-architecture.md)

See the [issue tracker](https://github.com/Ri0n/AnyKeep/issues) for planned
features, bug reports, and enhancement requests.

## Credits and third-party assets

- **Icons:** Select icons used in this project are sourced from the [KDE Breeze Icons](https://kde.org) theme, licensed under the [GNU LGPLv2.1+](https://gnu.org).
