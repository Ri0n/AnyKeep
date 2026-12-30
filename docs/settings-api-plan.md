# Common settings API

## Status

Implemented. Plugin and storage configuration no longer crosses the public API
as `QWidget *` or `QDialog *`. Desktop and Android render the same controller
and QML component.

## Contract

`SettingsProviderInterface` exposes:

```cpp
QUrl settingsComponent() const;
SettingsController *createSettingsController(QObject *parent);
```

`NoteStorage` exposes the same pair directly. A provider may return the shared
`qrc:/qml/SettingsForm.qml` for schema-driven settings or a custom QML component
for complex workflows.

`SettingsController` is a UI-neutral `QAbstractListModel`. Its standard field
schema covers text, password, multiline text, boolean, integer, choice and
read-only values, descriptions, placeholders, ranges and restart requirements.
It owns validation, Apply and Reset semantics. A custom QML page may add
provider-specific properties and invokable commands while retaining the same
Apply/Reset lifecycle.

```mermaid
flowchart LR
    PROVIDER[Plugin or NoteStorage] --> CTRL[SettingsController]
    PROVIDER --> COMPONENT[QML component URL]
    CTRL --> DESKTOP[SettingsWindow.qml]
    COMPONENT --> DESKTOP
    CTRL --> MOBILE[Plugin/Storage settings page]
    COMPONENT --> MOBILE
```

## Implemented providers

- local file storage;
- Nextcloud storage;
- Gemini speech provider;
- OpenAI Whisper speech provider;
- KDE integration options;
- Hunspell dictionary selection/download;
- XMPP account, encryption-key and OMEMO controls.

XMPP key-conflict recovery is implemented as an asynchronous, UI-neutral
controller rendered by a plugin-internal QML workflow. The same recovery and
incoming-device trust dialogs are presented in the active Qt Quick window on
desktop and Android; the XMPP sources no longer contain a QWidget workflow or directly link Qt Widgets.

## ABI and compatibility

Removing the old widget-returning storage/plugin settings methods and changing
desktop integration to `QWindow *` are ABI-breaking changes. The libanykeep
SONAME was bumped for that transition. Removal of the remaining legacy desktop
widget adapters and the new tray interface in 4.1 raise the library SONAME to
`ANYKEEP_ABI_VERSION=5` and the plugin IID to `PluginInterface/4.2`. External
plugins must be rebuilt against the new headers.
