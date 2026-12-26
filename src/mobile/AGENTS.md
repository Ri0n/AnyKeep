# Mobile application shell map

This directory owns the Qt Quick/Android application shell. Shared models,
storage orchestration, and reusable editor/manager QML remain in `libanykeep`.

## Ownership

| Area | Owner |
| --- | --- |
| Process/application composition | `main.cpp`, `mobileapplication.*` |
| Root navigation and pages | `Main.qml`, `RootPage.qml`, page QML files |
| Mobile editor chrome | `NoteEditorPage.qml`, `MobileNoteTopBar.qml`, `MobileNoteActionBar.qml` |
| Android intents, permissions, sharing/services | `androidplatformservices.*` |
| Mobile editor platform adapter | `mobileeditorplatformbackend.*` |
| Bundled plugin registration | `mobilebundledplugins.*`, `plugins/CMakeLists.txt` allow-list |
| Shared QML resource aliases | `src/mobile/CMakeLists.txt` |

## Boundaries

- Do not copy shared QML into this directory. Add it to `libanykeep/qml/` and
  preserve its resource alias in `src/mobile/CMakeLists.txt`.
- Keep Android APIs behind `AndroidPlatformServices`; shared core and QML must
  remain usable by the desktop host.
- Mobile plugins use the explicit bundled allow-list and the same implementation
  as desktop plugins. Registration code must not contain provider behavior.
- Keep navigation/page state in the shell; document, folder, draft, and storage
  state belongs to shared controllers.
- `QInputMethod.keyboardRectangle` arrives in **physical pixels** on Android,
  while QML items/layouts use device-independent coordinates. Convert it through
  `Shared.KeyboardInsetsImpl::keyboardTop()` before mapping to an item; raw
  `keyboardRectangle.y` clamps to the page height and leaves bottom bars under
  the IME. Other platforms already report scene units; the helper
  handles that distinction.
- Android 11+ (API 30) has `WindowInsetsAnimation.Callback`, which the custom
  `AnyKeepActivity` installs on the child Qt window. `AndroidKeyboardInsets`
  exposes its interpolated `keyboardTop` to QML as `nativeKeyboardInsets`; use
  that (via `keyboardTopFromWindow`) before falling back to the Qt rectangle.
  API 28/29 have no animation callback and use the visible display frame
  fallback. Do not replace Qt's decor-view insets listener.

## Verification

For shared editor/manager QML, run the corresponding desktop headless tests
first (`editor` label or `notesmanagerqml_test`). For shell/C++ changes, build
the configured `anykeep_mobile` target; Android packaging/device checks remain
separate from the desktop CTest suite.

## XMPP setup completion

The shared `XmppKeyResolutionHost.qml` runs in desktop and Android windows.
After successful user-confirmed completion it closes its own dialog and
optionally calls `hostItem.window.showNotesAfterXmppKeyResolution()` when
provided by the mobile `ApplicationWindow`. `Main.qml` owns the
`StackView` and pops settings pages to the root `Notes` page; if the
wizard opened automatically while already at root, nothing is popped.
Cancelled or unsuccessful flows must not navigate. Only Settings pages opt in, so a dialog triggered while editing a note will not close that editor. Desktop/standalone hosts
do not expose this method and continue their existing behavior.

## Remote storage connectivity indicators

`StoragesPage.qml` reads `connectivityState` and `connectivityText` from
`StoragePriorityModel`, using an icon badge **and** a plain-text status.
`NotApplicable` (local PTF) has no badge. Unlike the `accessible` role,
connectivity must reflect the live XMPP connection: an offline-cached
storage can still be accessible for reading and accepting queued writes.
Color is supplemental; labels are always visible and use the theme palette.

The same statuses drive desktop storage settings and system-tray
indicators through `TrayIconUtils`, so the mobile shell must not implement
its own polling or infer network health from visible notes.

Storage priorities use the shared flat-list reorder controller. Touch row
holds lift the storage only after the platform threshold; fast swipes
(including those starting in the overflow target) remain scrolling gestures.
Short taps open storage settings. The overflow menu retains explicit up/down
actions for accessibility; both menu and drop commit by stable storage ID
through `StoragePriorityModel::moveStorageToRow`.

## Android share and editor recovery

- Incoming intents enqueue URI descriptors, not file contents. The Android
  UI thread must not query or read providers. Use `MobileMediaImporter` for
  both the editor picker and Share, including the shared file ownership
  choice; `LocalMediaStore::importSource` handles chunked encrypted import.
- An incoming share takes precedence over recovering unowned Editing drafts.
  Close a live editor through the usual draft-aware path before changing the
  navigation stack. Do not discard the queued request if that close fails.
- Normal phone lock/background is a semantic editor close; exceptions are
  app-owned external activities and incomplete share/import transactions.
  Never mark an interrupted Editing record ready just because the app starts.
- A native keyboard observer's availability is distinct from the hidden IME
  state. Reject callbacks for a released/replaced window.
