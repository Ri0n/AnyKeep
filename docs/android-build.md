# Android build

AnyKeep has a Qt Quick Android target. An Android kit enables
`ANYKEEP_BUILD_MOBILE` automatically; desktop builds continue to use the desktop
application and the shared Qt Quick editor.

## Supported baseline

- Qt for Android: version declared by `qt.minimum_mobile` in `dependencies.lock.json` or newer;
- minimum Android version: **Android 9 / API 28**;
- primary release ABI: **arm64-v8a**;
- desktop/shared sources retain the baseline declared by `qt.minimum_desktop` in the same lock file.

The mobile API floor comes from the dependency lock and may differ from the
desktop floor because Qt is deployed with the APK/AAB. CI/packaging install the
Qt toolchain selected by `qt.toolchain_version`; Linux uses its system Qt. `QT_ANDROID_MIN_SDK_VERSION` is set to 28 on `anykeep_mobile`.


## Static ARM64 APK

CI and packaging use the same digest-pinned ARM64 SDK as MatterLeast.
The setup action extracts Qt 6.12.1, FFmpeg, OpenSSL, the JNI dispatcher,
patched Android QtKeychain, QCA and Cyrus SASL. AnyKeep builds the locked
Iris and links only the SDK's OpenSSL and Cyrus SASL providers for Private
Notes. CI checks the QCA and SASL pins and rejects qca-android in the link
map. All mobile plugins, the application core and Iris share one QCA
instance in the application library.

The static build links with section garbage collection and strips a copy
of the application ELF for packaging. CI checks the link map, the exact
packaged ELF, system dependencies, a single native library (up to 112 MiB)
and a 140 MiB APK limit. The emulator checks that the signed APK opens
and renders content. See `.github/scripts/build-static-android.sh` for the
CMake and Gradle steps.

The SDK only targets ARM64. x86_64 uses shared Qt and the existing 32 MiB
application ELF limit. The same signing and APK size checks apply.

## APK signing in CI

The shared Android build action selects exactly one Release APK, aligns it with
`zipalign -P 16`, then signs it with `apksigner`. Signature and alignment checks
and the native payload audit run against the final APK in `packages/` before
artifact upload. An unsigned Gradle Release output is never published directly.

The packaging workflow accepts these GitHub repository secrets:

- `ANDROID_SIGNING_KEYSTORE_BASE64`: base64-encoded persistent keystore;
- `ANDROID_SIGNING_KEY_ALIAS`: signing key alias;
- `ANDROID_SIGNING_STORE_PASSWORD`: keystore password;
- `ANDROID_SIGNING_KEY_PASSWORD`: key password.

The packaging workflow requires all four secrets and fails if any is missing;
published APKs always use the persistent key. PR CI explicitly enables
`allow-debug-signing` and uses temporary keys without access to release signing
secrets. These test APKs have a different certificate between builds and cannot
update installations signed with the persistent key. Keystore files are removed
after signing and passwords are passed through environment variables.

## Production Qt plugin pruning

Both builds exclude QML tooling and retain Material and Basic. The shared
x86_64 build filters unused style imports before androiddeployqt. The
ARM64 SDK already restricts Qt Quick Controls to these two styles.

## Qt Creator setup

1. Install the Qt version in `dependencies.lock.json` (`qt.toolchain_version`)
   for Desktop and Android, including the `arm64-v8a` Android architecture
   and Qt Quick Controls.
2. In **Preferences > SDKs > Android**, configure a 64-bit JDK and let Qt
   Creator install the SDK, NDK and build tools required by that Qt version.
3. Open the repository's root `CMakeLists.txt` and select the generated Android
   `arm64-v8a` kit.
4. Install Conan 2 (on Debian/Ubuntu, use `sudo apt install pipx` followed
   by `pipx install 'conan>=2,<3'` and `pipx ensurepath`).
   Make sure Conan is in Qt Creator's PATH, or set `ANYKEEP_CONAN_COMMAND`
   to its executable. Android kits enable
   `ANYKEEP_USE_CONAN` by default; if updating an existing kit, set it to ON
   in the CMake configuration. AnyKeep generates a target profile from the
   active NDK, ABI, API level, Clang and STL, and detects a native build profile.
   Both profiles are local to the build directory (`conan/host.profile` and
   `conan/build.profile`); the shared Conan package cache is preserved.
   No global `default` profile is required or modified. Advanced users can
   supply their own files through `ANYKEEP_CONAN_HOST_PROFILE` and
   `ANYKEEP_CONAN_BUILD_PROFILE`. AnyKeep consumes CMakeDeps targets
   without replacing Qt's toolchain. Only libarchive and its ZIP dependencies
   are resolved for mobile. The first configure may build missing packages.
   To use an independently built static SDK instead, set
   `ANYKEEP_USE_CONAN=OFF` and provide `LibArchive_INCLUDE_DIR` and
   `LibArchive_LIBRARY`.

   Configure the project. `ANYKEEP_BUILD_MOBILE` is enabled automatically when
   the Android toolchain sets `ANDROID`; the build target is `anykeep_mobile`.
5. Select an emulator or a device with USB debugging enabled, then Build and
   Run. Qt Creator invokes `androiddeployqt` and packages the target as an APK.

A non-Android kit may still build `anykeep_mobile` as a QML-shell preview by
passing `-DANYKEEP_BUILD_MOBILE=ON`. Android-only services are disabled in that
configuration.

## Current boundary

Android and desktop share `NotesModel`, `NotesSearchModel`, `RecentNotesModel`,
`NotesWorkspaceController`, `PluginListModel`, `StoragePriorityModel`,
`NoteEditor`, the structured QML editor, find bar, adaptive toolbar, dialog
service and settings controllers. Android opens in the flat Recent view;
desktop defaults to the storage-grouped tree.

PTF is registered through the same core startup function on both platforms.
Android plugin discovery uses the explicit bundled factory registry documented
in [Android bundled plugin loading](mobile-plugin-loading.md). Nextcloud is
always included. CI uses Iris for Private Notes on both ABIs.
Shared Qt builds use the per-ABI OpenSSL runtime pair from
`ANYKEEP_ANDROID_OPENSSL_ROOT`. The x86_64 APK audit verifies that the
QCA OpenSSL provider links against the packaged pair.

Android platform services currently provide:

- system Share chooser for note text;
- system document picker for exporting `.txt` or `.md`;
- opt-in Android speech recognition with runtime microphone permission;
- pinned launcher shortcuts that open a specific persisted note;
- receiving shared files through `ACTION_SEND`/`ACTION_SEND_MULTIPLE`, with a
  note picker or new-note creation and an optional comment inserted together
  with the attachments. `QtActivity` uses `singleTask` so a share intent from
  another task is delivered through `onNewIntent`; starting a second Qt
  activity while Qt is already running makes `QtActivityBase` restart and exit
  the process. While the share target is open, the regular notes screen is
  reduced to its three note tabs, a compact shared-file summary with an
  optional comment, the add button and Back. Search, settings, selection,
  context menus, swipe delete, drag/reorder and folder management are hidden
  or disabled; choosing a note on any tab or creating a new one resolves the
  share and returns to the normal application UI.

There is no separate Android PrintManager integration. Printing, when offered by
an installed application or print service, is reached through the system Share
flow. There is also no manual Save action: editing checkpoints are automatic;
Share and Export are explicit external-output operations.

## Android list title visibility

The shared `NoteListRow` displays the `title` role from
`RecentNotesModel`. On Android touch layouts, its title label takes the
foreground from the **Material theme**, which is configured by the
`ApplicationWindow` in `src/mobile/Main.qml`. Desktop delegates continue
to use the generic Qt palette. An empty published title uses the same
`Untitled note` presentation fallback as a pending draft; this is a UI
fallback and does not change the stored note body/title or PTF file.

The touch list's QML regression test checks that the visible label displays
the model title and tracks a subsequent title role update. PTF storage
round-trip tests separately cover extraction of an explicit first-line title.
Device verification should include both light and dark theme and a newly
created PTF note.

## Remaining hardening

- physical-device IME, predictive-input and speech-service tests;
- background, process-death and draft recovery tests;
- rotation and selection restoration;
- launcher shortcut behavior for an already running activity;
- Share/content-URI compatibility across common applications;
- bundled crypto/native-library verification;
- arm64 release builds, signing, AAB metadata and store validation.
