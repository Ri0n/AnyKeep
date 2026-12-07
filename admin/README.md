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
and both Plasma applets. All platforms use these shared application
catalogs; there are no separate mobile or Plasma TS directories.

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
reviewed TS files from `$sync/merged/translations/` to `translations/` in the checkout.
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
Prepare a differential target upload from the clean, committed checkout.
The snapshot must be a fresh translator-mode pull of both resources, including
their sources. A missing target requires explicit approval with
`--new-language LANG` (repeat for multiple languages).

```bash
upload="$sync/upload"
python3 admin/prepare-transifex-upload.py prepare "$sync/snapshot" "$upload"
```

Review `$upload/report.json` before running the resource-specific, explicit
language commands printed by the script. Only finished, nonempty translations
for existing source keys with matching placeholders are staged. Divergent
nonempty server values are reported as conflicts, never overwritten by this
tool; review both variants in the report and resolve in Transifex separately.
The output must be new and outside the checkout. The script never runs tx
or changes the checkout. Do not use `--all` or `--force` for target uploads.

Plural entries are deferred by default and are published separately because
Qt and Transifex CLDR form counts can differ. Use `--plurals` in a fresh
output directory, optionally limiting the upload to one or more languages
with repeated `--language LANG` options.

The plural upload accepts only complete forms matching the remote exported
shape (including the preserved fourth form for Russian, Ukrainian and Polish).
If the fourth form is empty, the explicit translations in
`admin/transifex-plural-other.json` may supply it for known sources; other
messages are deferred. The import records the unused fractional form and
collapses identical Turkish forms. Existing nonempty plural translations are
protected too.

Separate plural uploads for German, Polish, Russian and Turkish were
round-trip verified against Transifex on December 7, 2026. All 26 catalogs
retained their existing active translations, and a repeated plural preparation
produced no uploads or deferred entries. This does not establish compatibility
with untested plural shapes; those remain deferred for review.

After publishing, use a new isolated snapshot (same pull commands as above),
then verify the result:

```bash
python3 admin/prepare-transifex-upload.py verify "$sync/snapshot" "$upload" "$verify"
```

The verifier fails for lost active translations, unexpected value changes,
unconfirmed uploads or changed source keys. Retain both snapshots and reports.
Coordinate with translators during publication: CLI timestamp checks are not
a concurrency guard. If other translators make legitimate concurrent changes,
review them rather than rerunning the upload blindly.

Android uses the same application catalogs as desktop. The former mobile
catalogs were redundant: 558 of 566 keys matched exactly, and eight bundled
plugin labels matched the fully qualified AnyKeep C++ class contexts. The
migration verified all nonempty translations, their statuses and source
locations before removing the redundant files. Do not create a separate
mobile resource in Transifex.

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
