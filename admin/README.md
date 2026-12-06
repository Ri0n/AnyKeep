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
Use `./admin/update-translations.sh --keep-obsolete` during synchronization to
keep historical translations and disable same-text and similar-text heuristics.
Use `//:` comments immediately before ambiguous translatable source strings so
that Qt Linguist retains translator context in `<extracomment>`.

The extension filter precedes the directory arguments because lupdate scans
directories while parsing the command line. GNOME Shell's GJS files are not
Qt sources; the current JavaScript helpers have no Qt translation calls.
If Qt-translatable JavaScript is added, include its files explicitly rather
than recursively scanning GJS. Plugin metadata catalogs are maintained
separately ([details](../translations/PLUGIN_METADATA.md)); GNOME's gettext
PO files are also outside this Qt update.

## Transifex synchronization

The GitHub integration uses `translations/transifex.yml` to import English
source catalogs from master and send translation changes back as pull requests.
Existing translations changed in Git are not automatically re-imported for
languages that already exist on Transifex.

Install the [Transifex CLI](https://github.com/transifex/cli) and configure
a personal API token in `~/.transifexrc` or the `TX_TOKEN` environment
variable. Never commit credentials. The checked-in `.tx/config` maps existing
resources to the local TS files.

### Import and review translations

Run from the repository root. Set `base` to the Git revision before the local
translation edits you want to protect. On a feature branch based on master,
use its merge base with master.

```bash
base=$(git merge-base HEAD origin/master)
sync=$(mktemp -d)
find . -type f -name '*.ts' -print0 | tar --null -T - -cf "$sync/local-ts.tar"
mkdir -p "$sync/snapshot/.tx"
cp .tx/config "$sync/snapshot/.tx/config"
(
    cd "$sync/snapshot"
    tx pull --translations --all --force --mode translator --minimum-perc 0 &&
    tx pull --source --force
)
python3 admin/merge-transifex.py "$sync/snapshot" "$sync/merged" "$base"
```

The `translator` export includes unreviewed translations and leaves untranslated
entries empty. Check the CLI exit status and the expected resources and languages
in the snapshot. The export can carry historical entries from the English
template. Qt's `lconvert` gives the last file precedence even when its translation
is empty. The merge script protects nonempty local translations and prefers the
server on conflicts with unchanged Git translations. It uses exact Qt message
keys, stages a refresh with `lupdate`, and compiles the catalogs with `lrelease`.
Set `LRELEASE` to select a matching Qt installation when needed.

Review `report.json`, the staged TS files and the Qt tool logs in `$sync/merged`.
The report includes superseded variants and historical messages. Copy the
reviewed TS files from `$sync/merged/translations/` and
`$sync/merged/src/mobile/translations/` to their matching paths in the checkout.
Run `git diff --check` and keep the snapshot and backup until the synchronization
has been verified. Plugin metadata takes its active keys from
`translations/plugin_metadata_en.ts`.

### Publish from master

After the translation changes are merged and publication is authorized, take
a fresh snapshot using the commands above. Review pending Transifex PRs and
reconcile remote changes before publishing. The GitHub integration may already
have uploaded the English source files. Compare the downloaded sources first.

The two flags in `.tx/config` apply to source uploads. `replace_edited_strings`
is disabled to protect source text edited on Transifex. `keep_translations`
preserves translations when the same Transifex key has new source text. AnyKeep's
ordinary Qt messages use the source text and context as their identity, so a
changed source or context can produce a new key regardless of this setting.
Plugin metadata uses stable IDs as keys and enables `keep_translations`.
Review translations when a metadata description changes meaning. Deleted keys
and old versions belong in the pre-upload snapshot.

```bash
app=o:rion:p:anykeep:r:ad3aa8e1d8064a38907c4731de6d7948
metadata=o:rion:p:anykeep:r:ddf1633a0e1074b98a0ad511c40ce794
./admin/push-translations.sh source "$app" "$metadata"
```

Verify the updated source files and all existing translations with another
isolated pull before uploading target languages. Check that the upload completed
for both resources, and reconcile translations added since the previous snapshot.
When preparing target uploads, review the plural forms and all differences from
the fresh snapshot. Use `lconvert -no-obsolete -no-untranslated` on the approved
catalogs in a separate upload directory if they contain history. Copy
`.tx/config` and only the approved catalog files to the upload directory.
With this directory layout the CLI uses the files for existing target languages.
In CLI 1.6.17, both `--all` and explicit `--languages` can add missing languages.

```bash
(cd "$upload" && tx push --translation --all "$app" "$metadata")
```

Only use `--all` in the isolated upload directory with approved files: it can
register new target languages (for example Turkish). Do not use it in the
checkout. Keep CLI timestamp checks enabled, but do not treat them as a
concurrency guard: staging gives files fresh timestamps. Take a fresh snapshot
immediately before publication, reconcile changes, coordinate with translators
during the upload, inspect skips, and pull again to verify the published values.

Do not create a separate Transifex resource for the mobile catalogs: 558 of
the 566 active mobile keys already occur in the shared source catalog. The
remaining eight are bundled plugin names and descriptions. Keep the mobile
catalogs for runtime compatibility until their translations can be reconciled
with the shared catalog and stable plugin metadata. Do not publish duplicate
strings for translators to maintain twice.

Transifex review status and Qt's `unfinished` flag are not equivalent. Import
unreviewed translations; do not bulk-mark existing unfinished Qt messages as
finished, since some contain heuristic matches or incomplete plural forms.
Review the staged values and placeholders before changing their Qt status.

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
