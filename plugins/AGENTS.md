# Plugin contributor map

Plugins implement optional integrations behind interfaces from `plugins/` and
`libanykeep`. Desktop plugins are dynamically discovered; the mobile allow-list
builds selected plugins as bundled static libraries.

## Isolation rules

- Keep provider protocols, DTOs, settings, and retry policy inside their plugin.
- Depend on `PluginHostInterface`, `NoteStorage`, and provider interfaces; do not
  add concrete plugin dependencies to `libanykeep`.
- A bundled plugin and its desktop counterpart must share the same implementation
  and metadata semantics. Do not fork behavior for mobile in a second backend.
- Preserve asynchronous ownership: data retained across queued calls/coroutine
  suspension is passed or captured by value, and shutdown cancels stale work.
- Never weaken TLS/certificate validation or log credentials, plaintext keys,
  access tokens, note bodies, or decrypted media.

## Plugin routing

| Plugin | Main entry point | Settings owner | Focused tests |
| --- | --- | --- | --- |
| `baseintegration` | `baseintegration.*` | none | `pluginmetadata_test` |
| `cinnamon` | `cinnamon.*` | none | `pluginmetadata_test` |
| `gemini` | `geminiplugin.*` | controller in `geminiplugin.cpp`, shared `SettingsForm.qml` | `pluginmetadata_test` |
| `gnome` | `gnome.*` | none | `pluginmetadata_test` |
| `kdeintegration` | `kdeintegration.*` | controller in `kdeintegration.cpp`, shared form | `pluginmetadata_test` |
| `localwhisper` | `localwhisperplugin.*` | `ModelSettings`, model catalog in `models.h` | `localwhisper_test` |
| `macosx` | `macosx.*` | none | `pluginmetadata_test` |
| `nextcloud` | `nextcloudplugin.*` | `nextcloudstorage.cpp`, shared form | `nextcloudcategory_test`, `nextcloudworker_test`, `nextcloudstorage_test` |
| `openaiwhisper` | `openaiwhisperplugin.*` | controller in entry point, shared form | `pluginmetadata_test` |
| `punctuation` | `punctuationplugin.*` | `ModelSettings`, model catalog in entry point | `punctuation_test` |
| `spellchecker` | `spellcheckplugin.*` | `SpellcheckSettings.qml` and controller in entry point | `settingsqml_test`, `pluginmetadata_test` |
| `tomboy` | `tomboyplugin.*` | none | `tomboyfolderoverlay_test`, `pluginmetadata_test` |
| `yandex` | `yandexplugin.*` | `YandexSettings.qml`, `yandexsettingscontroller.*` | `yandexspeechutils_test` when Multimedia is available |
| `xmpppubsub` | `xmppplugin.*` | `XmppSettings.qml`, `xmppsettingscontroller.*` | read `xmpppubsub/AGENTS.md` |

Local inference plugins provide their own model catalogs and inference code.
Use `libanykeep/modelmanager.h` for downloads, settings and file lifetime.
Capture the selected model when a job starts and use `startWorker()` to
keep its files in use until the worker exits.

Read the plugin's scoped map before touching Nextcloud or XMPP. Test target
availability follows optional Qt/provider dependencies in CMake.

## XMPP connection indicators across tray implementations

The default and macOS system-tray implementations are private to the
integration plugins. The shared wrapper and status binding are in
`plugins/commontray/`; Linux and Windows native backends are in
`plugins/baseintegration/tray/` and the AppKit backend in
`plugins/macosx/tray/`. Compile the selected backend into the consuming
plugin via `anykeep_add_native_tray`, never into `libanykeep`.

Both implementations call `setupNativeTrayIcon`, which subscribes to
`NoteManager::storageChanged` and projects the storage's transport
connectivity into the tray icon badge, tooltip and read-only menu action.
A local cache that remains accessible offline must never produce a green
online indicator.

KDE's Plasma applet is a **separate process**, not a `QSystemTrayIcon`.
`AnyKeepDBus::storageConnectivityJson` returns the same provider-neutral
state with a user-readable summary; `storageConnectivityChanged` prompts
the applet to refresh without polling. The Plasmoid model clears status on
service exit and ignores stale asynchronous replies. The compact applet
overlays the matching badge and includes the status in the tooltip.

Do not import the XMPP plugin types into the tray/plasmoid. Treat
`NoteStorage::ConnectivityState::NotApplicable` as "no indicator" for
local storages, not as a disconnected remote account.

## Tray search implementations

The `baseintegration` popup (Windows and fallback Linux desktops) filters titles
and tags immediately. A nonblank query reveals **Search in text**, which uses
`GlobalNoteFinder` after a short debounce and matches pending draft bodies
locally. Cancel the finder on query changes and popup destruction; pending
edits must override matches from the stored version of a note.

The Plasma applet uses `notesJson` for title/tag search and
`bodySearchNotesJson` to scan bodies asynchronously with a per-client search
ID. Reuse the search for pagination, cancel it when the query or mode changes
or the popup closes, and discard it when the calling D-Bus client disappears.
Pending draft bodies override stored matches. GNOME and Cinnamon continue to
use `notesJson` for titles/tags. The macOS native tray menu has no search field. The shared notes manager has its own **Search in text** control on all
desktop platforms; do not confuse it with the separate tray implementations.

## Tray list size and scrolling

`ui.menu-notes-amount` controls the preferred visible row count, never a limit
on note data. The fallback popup keeps all matching notes in its scrollable
list. `notesJson` returns `visibleRows` separately from pagination; Plasma,
GNOME and Cinnamon use it for popup sizing and fetch further pages while
scrolling. Retain the load-more button as a keyboard-accessible fallback.
macOS receives the full list and uses native menu sizing and overflow scrolling.
