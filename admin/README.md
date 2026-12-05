# Updating Qt translation catalogs

Install Qt 6 Linguist tools (on Debian/Ubuntu: `sudo apt install qt6-l10n-tools`)
and run from the repository root:

```bash
./admin/update-translations.sh
```

Set `LUPDATE=/path/to/Qt/6.x/bin/lupdate` to select a different Qt 6 installation.
No CMake configuration, Android SDK or enabled plugins are required.

The script updates every existing `translations/anykeep_*.ts` catalog from
the application's C++, UI and QML sources, including all plugins, Android
and both Plasma applets. It also updates every existing
`src/mobile/translations/anykeep_mobile_*.ts` catalog from the mobile shell
and shared QML, preserving existing translations in the mobile catalogs.
The Plasma applets use the shared AnyKeep catalogs; there is no separate TS
directory for them.

Existing translations are retained when the context/source match, new messages
are marked unfinished and obsolete messages are removed. Review the diff before
committing; in particular check any heuristic matches and changed contexts.
Use `//:` comments immediately before ambiguous translatable source strings so
that Qt Linguist retains translator context in `<extracomment>`.

The extension filter precedes the directory arguments because lupdate scans
directories while parsing the command line. GNOME Shell's GJS files are not
Qt sources; the current JavaScript helpers have no Qt translation calls.
If Qt-translatable JavaScript is added, include its files explicitly rather
than recursively scanning GJS. Plugin metadata catalogs are maintained
separately ([details](../translations/PLUGIN_METADATA.md)); GNOME's gettext
PO files are also outside this Qt update.

# Local XMPP reset on Windows

Close AnyKeep, including its tray application, and run from the repository root:

```powershell
# Preview; this does not modify files or credentials.
.\admin\reset-local-xmpp.ps1

# Back up and reset the configured XMPP account.
.\admin\reset-local-xmpp.ps1 -Apply
```

The script reads the account and storage instance from AnyKeep's Windows
settings. It removes the account's note encryption key from Windows Credential
Manager, moves the Iris/QXmpp OMEMO identity/session/trust files out of the data
directory, and clears all cached PubSub nodes for the configured storage instance.
This lets the next start exercise key recovery and OMEMO initialization again.

Backups go to `build/_diagnostics/xmpp-reset-*`, with a file manifest and a
`note-key.dpapi` credential backup protected for the current Windows user.
The script never prints or writes the plaintext key. File moves are rolled back
if removing the credential fails. `-WhatIf -Apply` previews the operation too.

The connection password, account settings, server notes/devices, drafts, media,
Jingle publication records and other storage instances remain intact. The shared
local-data key and OMEMO file-protection key also remain intact; the latter still
protects Jingle publication records. Previous reset backups are not removed.

`-DataRoot` overrides `%LOCALAPPDATA%\R-Soft\AnyKeep`; `-BackupRoot` changes the
backup parent directory. Linked state files or directories are rejected.

Isolated fixture checks (no real keychain or application data access):

```powershell
powershell -NoProfile -File tests/reset_local_xmpp_test.ps1
```
