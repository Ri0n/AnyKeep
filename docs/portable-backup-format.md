# Portable backup and restore (issue #205)

## Design

PTF is the portable note representation. A backup is a directory containing
one ordinary PTF storage per source provider (or draft group), together with
a small origin manifest. Markdown notes and sidecar attachments are usable
without AnyKeep. Compression/archiving and password protection are independent
optional transport transformations, not a new note storage format.

The shared core owns snapshot conversion and persistence. Android SAF and
desktop file selection are destination adapters. Neither is allowed to register
a temporary storage in NoteManager, modify the profile's PTF location, or
trigger publication of a backup copy.

## Implemented first stage

- Fixed-path PTF instances are independent of global storage configuration and
  legacy migration, including on Android.
- PTF materializes attachments through the existing authenticated MediaSource
  interface. It streams chunked media, handles externally linked files, and
  preserves relative references and sidecar metadata.
- PortableBackup::exportDirectory accepts loaded snapshots and the folder tree,
  creates a separate PTF directory for each source storage, and records the
  source storage ID, original note ID, optional draft ID, original format,
  tags, modification timestamp, and unavailable attachment references.
- The result explicitly distinguishes an incomplete export from a complete
  export. A missing attachment keeps its original URI and is recorded in the
  manifest. Failed destination writes and cancellation do not publish a
  destination directory. A staged tree is renamed into place only after the
  manifest is committed.
- No opaque provider backendData, remoteData, or keychain secrets are copied.
  Provider-specific nonsecret conflict tokens require an explicit portable
  representation before remote restore is implemented.

The existing single-note Markdown export remains separate.

Backup snapshot collection excludes the system Recycle Bin (by its stable
folder UUID), including drafts whose intended folder or recorded origin is the bin.
The catalog's existing folder resolution is shared with other consumers. Known recycled notes are skipped before
loading their bodies; final folder overlays are checked again before writing.
Intentional exclusions do not make a backup incomplete. Ordinary archived
folders remain included.

## Directory layout

    backup/
      manifest.json
      storage-1/
        .anykeep-folders.json
        Example.md
        Example/
          .anykeep-media.json
          diagram.png
      storage-2/
        ...

Each storage directory can be opened as ordinary PTF. The versioned origin
manifest maps directory and PTF note ID back to the source provider and note
or draft ID. It also reports provider coverage and unavailable attachments.
Provider IDs are metadata, never filesystem path components. Missing media are
not silently removed from the source note. The current writer does not yet
capture available portions of an incomplete media download.

## Snapshot collection

BackupSnapshotJob enumerates registered providers, including inaccessible
ones, through their asynchronous list and load jobs. It records failed
full loads (while preserving a readable cached body if supplied by the
list), marks offline providers and providers changed during collection
incomplete, and applies the application-wide folder assignments. It does
not use the synchronous network APIs. DraftManager::backupRecords captures
durable intents and dirty canonical editors at the start, without a
checkpoint write or changing publication eligibility.

Published notes and local draft versions are separate entries. The draft
group also records delete and transfer intents descriptively in the
manifest, including original storage/note IDs, draft IDs and state. A
restore must not replay those operations automatically. Opaque provider
backend state is excluded. This is a per-note snapshot collected over
time, not a distributed transaction across independent remote providers.

## Export operation

BackupExportJob joins snapshot collection, asynchronous keychain preparation
on the application thread, and PTF writing on a dedicated worker. Its phases
are Collecting, PreparingMedia and Writing, followed by Archiving and/or
Protecting as required, with phase-local progress. It
never blocks the application event loop waiting for a remote storage or the
keychain. The worker uses only detached snapshots and the initialized media
store. Cancellation stops collection or cooperatively stops copying, including
between media chunks and directory entries. A final publish gate
arbitrates cancellation against the directory rename; once the rename is
authorized, report the actual write outcome. Destroying the job requests
cancellation and joins the writer.

The manifest includes a sorted inventory of all staged regular files other
than the manifest itself, including hidden PTF indexes. Each entry has a
relative path and decimal byte size. The first public manifest format
(version 1) has no per-file SHA-256 inventory: ZIP provides entry CRCs and
password protection provides AEAD. Readable directory backups have no general
content-integrity guarantee. Attachment checksums calculated by the PTF writer
are retained in the backup sidecar metadata, without another file read.
Pre-release formats are not a compatibility target.
An independent SAF copy still needs destination verification.

## Read-only inspection

PortableBackup::inspectDirectory reads the bounded versioned manifest and
returns typed provider, note, draft, missing-media and file metadata for the
restore preview. It does not construct PTFStorage, resolve a media key, import
attachments, or mutate any provider. It recomputes coverage and counts, checks
the required PTF note and folder-index paths, rejects duplicate or aliased
paths, unexpected files and directories, traversal, symbolic links and
redirected entries, and checks declared file sizes without reading file payloads. A consistent but incomplete export is a valid preview
with complete=false.

The writer and reader enforce the same 32 MiB manifest limit. Portable note copies and
sidecar attachment names avoid case-folded aliases, and reserve PTF metadata
filenames instead of overwriting attachments with sidecar indexes.

The plaintext manifest is not authenticated. Its digest identifies the
inspected manifest for subsequent private staging, not the identity of the
author. Before actual restore, copy into private staging and revalidate there;
a successful inspection of an externally writable directory does not make it
immutable. The inspection does not validate all PTF document semantics or
authorize any automatic remote operation.

## Private restore preparation

PortableBackupRestore::prepareDirectory inspects a readable directory and
copies it once into an application-private staging parent, revalidating the
manifest before exposing the preview.
For ZIP and protected directory transports, prepareStaged takes ownership of
the existing private tree and its validated inspection; there is no second
copy. The prepared object removes the staging tree on destruction or failure.

PTFStorage::readSnapshot reuses the PTF document loader with strict
sidecar metadata. It reads attachment identities, filenames, sizes and
available checksums without importing attachment bytes, and rewrites only the
corresponding relative references. There is no temporary LocalMediaStore.
Unmaterialized anykeep-media URIs are not resolved by filename. Their
UUID, URI, expected size and checksum are retained from the backup manifest.
The prepared snapshots carry the original provider/note/draft identities,
folder, favorite and timestamp, but are detached from provider QObjects.
Draft deletion and transfer intents are still descriptive.

Preparation is a worker operation; cancellation is checked during file
staging and between notes. A single selected attachment import at recovery
time is not yet interruptible. PTF documents and indexes are limited to 32 MiB each during
preparation; media are streamed without that document limit. No live
profile data is written during preparation. The later commit operation
must transfer media into the destination profile, resolve conflicts and
handle routing explicitly.

## Recovery as new local drafts

The initial recovery commit path is deliberately lossless and non-destructive.
The caller selects prepared note versions and an optional configured target.
PortableBackupRestore::prepareCopies imports selected available media into
the destination profile's initialized media store, reusing verified private
PTF files and checking size and checksum again. New attachment UUIDs are
allocated for copies (including unavailable attachments) and the document
URIs are rewritten, so a restored copy cannot alias a live external-file
locator. Missing attachments remain missing with their expected fingerprint.
Original attachment identities remain in the isolated prepared snapshot.

FolderCatalogManager::mergeRecoveredFolders adds missing live folder records
using normal catalog validation, preserving existing records and assignments.
An existing deleted folder or a conflicting hierarchy requires an explicit
decision rather than silently overwriting the current folder tree.

DraftManager::stageRecoveredCopies is an application-thread commit into the
normal encrypted draft store. It allocates fresh draft IDs, preserves portable
user metadata, strips remote identities, transfer/delete intents and opaque
backend tokens, and writes Editing drafts only. It does not schedule
publication. A later explicit normal publication creates a new note. Failed
batch writes roll back newly written drafts when possible and report any
surviving IDs. Existing drafts are never overwritten.

Media preparation, missing-folder merge and draft batch commit are separate
operations; they are not a cross-store transaction. A failure or cancellation
may leave unreferenced encrypted blobs in the profile media cache, and a
subsequent draft-write failure does not undo already accepted folder imports.
Selection/destination validation and conflict preview must be completed before
orchestration invokes these operations. Conflict comparison is provided by the read-only preview below. Selection
and application of its recommendations remain follow-up work; no original
remote identity is used for publication.

## Conflict preview

BackupRestorePreviewJob compares each prepared version with its recorded
origin, using the existing asynchronous storage load API. Draft origins
are recovered from the manifest's draft metadata. A single indexed snapshot
of current local editing and deletion/transfer intents protects pending
local work. A configured but unavailable provider is distinguished from a
missing provider or an explicitly missing note.

Identical means matching observed portable content, folder, favorite, tags
and attachment identities, sizes and SHA-256 fingerprints. A timestamp
alone is insufficient, and an unknown fingerprint is not treated as equal.
Current provider bodies are converted using the existing transfer format
conversion. The preview is conservative about current local intents: these
are conflicts even if the bodies happen to match.

For conflicts, the configured DraftManager ConflictResolver supplies an
advisory decision and copy title. No draft is persisted, no resolver action
is executed, and no remote operation other than a load is requested.
The provider's observed state is not a distributed transaction or a promise
that a remote cached body is current. A user-approved selection and any
required revalidation must precede commit; in particular a suggested
Discard or Identical decision must not silently discard backup data.

## Shared restore orchestration

BackupRestoreJob runs private preparation on a worker, compares observed
provider versions on the application thread, and pauses at AwaitingSelection.
Every row requires a Skip, KeepDraft or CreateCopy choice in preview order.
An incomplete source requires separate consent. An unconfigured target,
unsupported media or conflicting/missing folder is rejected before copying;
destination and folder validation is repeated before committing. The
folder preview and persistence use the same FolderCatalog merge operation.

The media key is prepared asynchronously, and selected attachments are
copied on a worker. The final commit imports folders if requested and
writes durable Editing drafts using DraftManager. CreateCopy accepts the
suggested conflict title when available, but does not publish; a
normal subsequent publication is a separate action. No automatic rule
routing or remote write occurs during recovery. Skipping is an explicit
user choice based on the observed preview, not a promise that the remote
version will remain identical.

Cancellation is cooperative until commit starts; the result reports
skipped rows, created draft IDs (including rollback survivors), whether
folder import succeeded and whether unused media may remain after failure.
A single media import is not yet interruptible. Folder, media and draft
stores remain separate persistence boundaries; this is not a crash-atomic
cross-store transaction.

## Password-protected PTF transport

ProtectedBackup operates on ordinary PTF trees, not a second note format.
Version 1 uses a public header.json containing the format, KDF identifier,
fixed iteration count (600000) and independently generated 32-byte salt.
Qt Network's PBKDF2-HMAC-SHA256 derives the 32-byte password key; no
keychain key, OMEMO key, or provider credentials are exported. Passwords
are encoded as UTF-8 without normalization. Argon2id can be introduced in a
later version with a separately bounded parameter profile; it is not part
of version 1.

The manifest is encrypted in manifest.enc. Individual inventoried files
are encrypted in opaque file-NNNNNNNN.enc entries in manifest inventory
order. Each has a fixed big-endian magic/version/plain-size header, followed
by 1 MiB plaintext chunks (including one authenticated record for an empty
file). Each record stores the existing SecureEnvelope AES-256-GCM nonce,
tag and ciphertext, using the PortableBackup key domain. The encrypted
payload includes the existing serialized associated-data context binding the
SHA-256 of the exact public header, opaque file identity, format version,
total plaintext size and chunk index. There are no untrusted variable-length
allocation fields. The encrypted manifest authenticates original paths and
the expected file lengths. File counts and sizes are not hidden.

Protection verifies the input PTF inventory, encrypts each file, reads back
and authenticates the ciphertext, then publishes only the encrypted tree
at the selected destination. Unlocking authenticates the manifest first,
uses the common structural manifest validator before creating paths,
requires the exact opaque file inventory and authenticates every chunk
before publishing a private temporary tree.
Cancellation or failure discards staging; the source is never modified.

The protected export/restore job factories require an existing application-private
staging parent. BackupExportJob writes ordinary PTF into a private temporary
directory and publishes only verified ciphertext. The intermediate PTF rename
does not consume the final publication gate, so cancellation remains possible
until the protected destination is published. The temporary plaintext tree is
removed before completion.

BackupRestoreJob authenticates and unlocks the selected protected tree in
private staging, then transfers ownership of the tree and authenticated
manifest inspection into recovery preparation and conflict preview.
The prepared tree lives with the restore job; destroying it removes
the private staging. A wrong password never reaches the selection
phase or mutates the profile. The password is not persisted.

The caller must choose a genuinely application-private parent; this API
does not establish sandbox policy. The current implementation does not
promise secure deletion on flash storage, cleanup after an abrupt process
termination, or zeroization of Qt strings. Android SAF remains follow-up work.

## Independent archive and encryption options

Expose two independent export options in the UI: Encrypt and Archive.
All four combinations use the same ordinary PTF tree and origin manifest
as their logical backup representation.

| Encrypt | Archive | Output |
| --- | --- | --- |
| No | No | Readable PTF directory |
| Yes | No | Protected PTF directory with individually encrypted files |
| No | Yes | Standard archive of the readable PTF tree |
| Yes | Yes | A single encrypted archive of the readable PTF tree |

When both options are enabled, first create a normal archive of the
readable PTF tree, then encrypt that archive as one logical object using
the common authenticated streaming encryption primitives. Do not archive
the individually encrypted PTF files and do not use archive-specific
password protection. Compression, when enabled by the archive format,
must precede encryption. The protected archive must authenticate its
format/header and the entire archive payload, including chunk ordering
and completeness, without buffering large attachments in memory.

Restore uses a seekable authenticated plaintext view over the protected ZIP.
Libarchive reads and authenticates chunks on demand, extracting directly into
private PTF staging, without writing a decrypted ZIP. All skipped records are
authenticated before the extracted tree is accepted. Never expose an
unauthenticated or partially extracted tree to the note loader.

Both options are independent on desktop and Android. Archive mode permits
a single SAF document, whereas directory mode requires a destination tree.
Only the final output may be published; intermediate plaintext directories
and archives for encrypted exports must remain inside private staging.

## Readable ZIP transport

PortableBackupArchive creates standard ZIP archives (ZIP64 when required)
of the verified PTF inventory using libarchive. Linux uses the system library, Windows uses Conan, and the Android and macOS
builds supply a pinned static library with platform zlib. No third-party source is vendored.

File contents are streamed through Qt devices, including Unicode filesystem
paths. The manifest is the first entry; the seekable ZIP reader requires the
central directory and validates the manifest before creating paths. Every
subsequent entry must match the validated inventory and declared size.
Libarchive validates entry CRCs. Duplicate names, encrypted or special entries, and unexpected
paths are rejected. Required storage directories are reconstructed from
the manifest. Extraction writes regular files into private staging. The writer
also reads back and validates the completed archive before publishing it.

The initial transport limits are 100,000 entries (including the manifest)
and 64 GiB of expanded data; these are not limits of the PTF format.
The reader uses bounded data buffers, but libarchive manages its own ZIP
central-directory metadata. BackupExportJob and BackupRestoreJob expose one format-explicit factory API
for all four transports. An empty password never downgrades a protected format. The ordinary PTF directory is staged
privately; only the final ZIP or encrypted archive consumes the export
publication gate. Restore authenticates protected ZIP chunks while extracting
and transfers the resulting private PTF tree directly to the recovery preview.

The protected ZIP transport begins with big-endian AKZP magic and a bounded
32-bit JSON header length, followed by the versioned header and one AKPB
chunk-authenticated payload. The header uses format anykeep-protected-zip
instead of anykeep-protected-ptf; the existing PBKDF2 parameters and
authenticated chunk context are reused with archive.zip as the logical file
identity. The payload authenticates its total length and each chunk index,
including the final chunk; truncation, extra bytes, header modification and
incorrect passwords prevent publication of the extracted tree. The maximum
ZIP payload is 65 GiB. The seekable QIODevice reader derives record offsets
from the authenticated format context and caches one 1 MiB decoded chunk.
No intermediate decrypted archive is created. The protected transport and
inner PTF manifest each start at version 1.

## Desktop backup dialog

The Note Manager toolbar opens the backup dialog. Export uses independent
Encrypt and Archive options, a new destination name, and password
confirmation when encryption is selected. A readable ZIP uses .zip and an
encrypted ZIP uses .akbackup; directory modes use a newly created folder.
The shared BackupController identifies the transport by contents, not the
suffix, and runs the existing export/restore jobs. A verified private restore
preview offers skip, keep draft or create copy, per-note destination mapping,
and explicit consent for an incomplete backup. All choices stage local drafts;
nothing is automatically published or overwritten. Desktop uses ordinary local paths. Android exposes all four formats through the
same dialog: CREATE_DOCUMENT / OPEN_DOCUMENT for archives, OPEN_DOCUMENT_TREE
for directories. The tree adapter uses DocumentsContract document IDs rather
than fabricated paths; it creates a new backup child, preserves exact names
(including hidden PTF sidecars), rejects path aliases, cycles and excessive
depth, and bounds the transfer to 100,000 entries and 66 GiB. Qt opens document
descriptors and transfers bounded chunks on the existing worker; each exported
file is read back and the resulting directory inventory is checked. The format
marker is transferred last. External writes are not atomic and an incomplete
backup may remain on error. Restore stages provider files privately, then uses
the same validation and preview; a readable staged PTF tree is adopted directly,
without a second full directory copy. Protected formats remain authenticated.
Device testing with real SAF providers is still required.

## Private staging lifetime

Desktop and Android initialize the same profile-owned backup-staging root at
startup. A process-lifetime QLockFile excludes concurrent cleanup and disables
staging if the lock or cleanup fails. Before accepting new operations, the
owner removes the abandoned private tree and recreates it; job-local temporary
directories still clean themselves up on normal completion. On Unix the root
has owner-only permissions. Symbolic links or redirected roots are rejected.
This is ordinary filesystem deletion, not guaranteed secure erasure. External
destination directories are never scanned or deleted by this startup cleanup.

## Remaining work

1. Capture provider-specific safe recovery metadata, recycle-bin history,
   partial media availability and safe application settings. Prevent
   destructive follow-up actions if coverage or verification fails.
2. Add optional credential export. Keep authenticated destination verification
   before offering uninstall.
3. Exercise SAF file and tree operations on devices with local and cloud providers. Verify external
   writes before offering the system uninstall confirmation.
4. Improve recovery folder conflict handling and retries/cleanup across
   persistence boundaries. Keep publication explicit after recovery.
   No automatic remote deletion or overwrite.
