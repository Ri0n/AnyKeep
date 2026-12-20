# Media storage architecture

Status: partially implemented. The shared encrypted local blob store, draft/cache
manifests, `anykeep-media:` references, image/audio insertion and playback, PTF
sidecars, and the Iris/XMPP remote-media transport are in place. Tomboy/Gnote
adapters and fully streaming local-at-rest blob I/O remain future work.

AnyKeep notes are Markdown documents. Attachments and inline media are addressed
from Markdown by a stable attachment UUID and a readable portable filename:

```markdown
[Project budget.xlsx](anykeep-media:/7f28c5de-5f48-4d44-918f-b24d5b672f30/project-budget.xlsx)
![Wiring diagram](anykeep-media:/d839a73b-9818-41aa-a939-59d50fce94fb/IMG_142315.png)
<audio controls src="anykeep-media:/9b82323d-6aa4-43d1-b547-acde11bd37fe/Audio_20260801_211300.m4a" title="Audio recording" data-anykeep-duration-ms="42000"></audio>
```

The UUID is authoritative. The final URI component is only a readable fallback
for raw Markdown, recovery, and export. Link text, image alt text, and the audio
`title` attribute are user-visible descriptions. The attachment manifest retains
the original filename. Audio duration is structural editor metadata; the player
also accepts the duration reported by the decoder at runtime.

## Design goals

- render useful Markdown both in rendered and raw-source modes;
- keep drafts and remote caches encrypted at rest;
- avoid copying large attachments when a note moves between a cache and a draft;
- support rerouting a failed publication to another storage;
- preserve original filenames without using unsafe names on disk;
- deduplicate immutable local content;
- keep storage-specific transports behind backend interfaces;
- support multiple configured storage instances per plugin.

## Hybrid storage model

AnyKeep uses logically separate draft and remote-cache records, but they refer to
one profile-wide immutable media store. Each record owns its manifest; the shared
store owns only encrypted bytes.

```mermaid
flowchart LR
    subgraph Records["Logical owners"]
        D1["Draft record"]
        D2["Another draft"]
        XC["XMPP cache instance"]
        NC["Nextcloud cache instance"]
    end

    subgraph Media["Profile-wide LocalMediaStore"]
        B1["Encrypted immutable blob A"]
        B2["Encrypted immutable blob B"]
        B3["Encrypted immutable blob C"]
    end

    D1 -->|"manifest reference"| B1
    D1 -->|"manifest reference"| B2
    D2 -->|"manifest reference"| B1
    XC -->|"manifest reference"| B1
    XC -->|"manifest reference"| B3
    NC -->|"manifest reference"| B2
```

This is hybrid rather than fully global storage: physical bytes are shared, while
ownership, synchronization state, original names, and remote metadata remain in
the draft or cache record that uses them.

An attachment blob is immutable. Editing an image or replacing a document creates
a new blob and updates the manifest. Existing notes and recoverable drafts continue
to reference the old content.

## Data model

The exact C++ API may evolve, but the persistent model should contain the following
information:

```cpp
struct MediaReference {
    QUuid id;                 // Attachment identity used by anykeep-media URIs.
    QByteArray blobId;        // Identity of immutable local content.
    QString originalName;     // Original display/export filename.
    QString portableName;     // Cross-platform fallback used in the URI.
    QString mediaType;        // Validated MIME type.
    qint64 size = 0;
    QByteArray checksum;      // Plaintext integrity metadata.
    QVariantMap remoteData;   // Backend-specific source/object metadata.
};
```

`DraftRecord` and `RemoteCacheRecord` each persist a list of `MediaReference`
objects. A media reference is not a filesystem path and does not contain encrypted
blob bytes.

```mermaid
classDiagram
    class DraftRecord {
        +UUID id
        +String body
        +PublicationState state
        +List~MediaReference~ media
    }

    class RemoteCacheRecord {
        +String id
        +String body
        +SyncState state
        +Map backendData
        +List~MediaReference~ media
    }

    class MediaReference {
        +UUID id
        +ByteArray blobId
        +String originalName
        +String portableName
        +String mediaType
        +Integer size
        +ByteArray checksum
        +Map remoteData
    }

    class LocalMediaStore {
        +put(stream) blobId
        +open(blobId) stream
        +contains(blobId) bool
        +sweep(liveBlobIds)
    }

    DraftRecord "1" *-- "0..*" MediaReference
    RemoteCacheRecord "1" *-- "0..*" MediaReference
    MediaReference "0..*" --> "1" LocalMediaStore : blobId
```

## Local ownership and source policy

Local image previews resolve the complete attachment identity (UUID, optional
content fingerprint and size) through `LocalMediaImageProvider` and
`LocalMediaStore`. A file kept in place can have no `blobId` until publication;
it must remain previewable through its encrypted attachment locator. QML URLs
carry no filesystem locators, and previewing never imports a second owned copy.
Legacy blob-only image URLs remain supported for immutable blobs and posters.

Promoting a linked file into encrypted storage records its verified fingerprint
behind the existing encrypted attachment locator. `managedReference()` resolves
this alias before checking the external file, so old un-fingerprinted note and
history references continue working even if the original file is removed. No
Markdown, manifest, undo or publication-state mutation is needed for this local
ownership operation. **Copy into encrypted storage** preserves the original plain
file; **Move out of encrypted storage** updates the local locators before removing
the managed blob. Both directions preserve attachment identity.

A `MediaReference` identifies content and intentionally does **not** identify where
that content lives on the current device. Local ownership is a separate concern.
When a user selects a filesystem-backed media file, the desktop editor offers two
policies:

- **Copy into encrypted storage** — AnyKeep owns an immutable encrypted local blob.
  The note remains usable if the original file is moved or deleted.
- **Keep file in place** — AnyKeep does not duplicate the payload. It stores an
  encrypted local source locator and fingerprints the selected file. The note
  depends on that file remaining available and unchanged.

External locators are local-only state, encrypted with the profile-local media
key. They never appear in `MediaReference`, Markdown, remote note metadata, XMPP
descriptors, or clipboard payloads. Consequently synchronizing a note to another
installation does not leak or pretend to synchronize a local filesystem path.
There are two kinds:

- an **attachment locator**, keyed by the attachment id, for a file linked with
  **Keep file in place** before its content has been fingerprinted;
- a **content locator**, keyed by the opaque `blobId`, for content whose plain
  file is its local home, for example after it was moved out of encrypted
  storage. Every reference to that content resolves through it.

Linking an external file computes the same keyed whole-object `blobId` as a
managed import, the normal plaintext SHA-256 checksum, and fixed-size local chunk
hashes. `ExternalFileMediaSource` maps random reads to those chunks, reads only
the chunks required by the caller, verifies each complete chunk before exposing
any bytes, and keeps a small verified-chunk cache for repeated decoder reads.
Changing a byte without changing the file size is therefore detected when the
affected range is read. Whole-object materialization also verifies every chunk
and the complete checksum.

Where content lives is store state, never note state: notes reference content,
and only `LocalMediaStore` knows whether it is an encrypted blob or a plain file.
The store looks for the managed blob first, then the attachment locator, then
the content locator, so a managed copy of the same `blobId` always wins. An
external source can therefore be promoted into managed storage without
rewriting the note or changing its media URI.

A fully downloaded remote cache is also store state: providers register
complete-cache `MediaSource` factories with `LocalMediaStore`, and
`LocalMediaStore::data(reference)` materializes those authenticated chunks into
one `QByteArray` without network I/O. Incomplete caches return an error. Callers
that need an all-or-nothing payload, such as clipboard image Copy, must expose
the action only when `MediaSyncService` reports the object complete; a partial
cache must not produce an empty or fragment-only clipboard image.

The reverse is `LocalMediaStore::moveToFile()`, offered by **Save To…** for
content in encrypted storage ("Keep only the saved file"). It writes the plain
file, fingerprints it to confirm the same keyed `blobId` and checksum, records a
content locator with chunk hashes, and only then deletes the managed blob. Every
note that references the content, including other notes and cached remote
copies, then uses the saved file; none of them changes. An interruption before
the blob is deleted leaves the managed copy in place, and it still wins. Once
content lives in a plain file, the desktop editor offers **Show in Folder**
instead of **Save To…**.

Mobile document pickers currently deliver copied bytes rather than a durable
platform document locator, so mobile insertion remains managed-copy-only until a
platform-specific persistent-reference implementation is added. Drag/drop and
paste also keep their existing managed-copy semantics; the explicit desktop file
picker is where ownership is currently selected.

## Blob identity and layout

The preferred blob identifier is a keyed content digest:

```text
blobId = HMAC-SHA-256(derived media-ID key, plaintext bytes)
```

It permits local deduplication without exposing a directly testable ordinary
content hash in filenames. The encrypted envelope still records and authenticates
the expected identifier, size, schema, and object kind.

A sharded physical layout avoids oversized directories:

```text
<AnyKeep data>/media/
  ab/
    cd/
      abcdef...blob
```

Blob files never use the original filename. Original and portable filenames are
encrypted manifest metadata.

## Encryption domains

Drafts, remote caches, and shared media use the same profile-local master key from
the operating-system keychain, but different derived encryption domains:

```mermaid
flowchart TD
    MK["Profile-local master key<br/>OS keychain"]
    KD["LocalDraft derived key"]
    KC["LocalRemoteCache derived key"]
    KM["LocalMedia derived key"]
    DR["Encrypted draft records"]
    CR["Encrypted cache snapshots"]
    MB["Encrypted immutable media blobs"]

    MK --> KD --> DR
    MK --> KC --> CR
    MK --> KM --> MB
```

All three use the same authenticated-encryption implementation. Domain separation
prevents a cache record, draft record, and media blob from being substituted for
one another. Media has one shared domain because every manifest refers to the same
physical `LocalMediaStore` object.

## Editing, publication, and rerouting

The note-level state machine, multi-editor lease rules, publication retries, and
conflict handling are defined in
[Note lifecycle architecture](note-lifecycle-architecture.md).

Blob bytes are written before the new manifest is committed. A crash can therefore
leave an unreferenced blob, which is safe and can be collected later. A manifest
must never reference a blob that has not been durably committed.

```mermaid
sequenceDiagram
    participant U as Editor
    participant M as LocalMediaStore
    participant D as DraftStore
    participant R as Remote backend
    participant C as RemoteCacheStore

    U->>M: Put attachment plaintext stream
    M-->>U: Durable immutable blobId
    U->>D: Save body and media manifest
    U->>R: Publish note and attachment

    alt publication succeeds
        R-->>U: Confirm remote IDs and revisions
        U->>C: Save confirmed body and manifest
        U->>D: Remove published draft
    else publication fails or is rerouted
        R-->>U: Error
        Note over D,M: Draft and local blob remain recoverable
        U->>R: Retry through selected storage backend
    end
```

Creating a draft from a cached note copies the body and manifest metadata, but not
the media bytes. Successful publication similarly installs references in the cache
without copying local blobs. Publishing to a remote service necessarily decrypts
the local blob stream and transforms or encrypts it for that service; this does not
modify the local blob.

## Garbage collection

Collection marks existing owners and sweeps unreferenced objects in
`LocalMediaStore`. The live sets use separate identities for managed blobs and
posters, attachment locators, and immutable partial downloads. An attachment
locator can resolve a UUID-only reference to a managed blob. Both the locator
and its resolved blob stay live in that case.

The worker reads encrypted drafts in every state, preserved draft stores, and
every on-disk remote-cache instance. Trash remains a root until the provider
durably removes the note. PTF owns complete attachments in its plaintext
sidecars. The collector validates those manifests and retains their attachment
identities, so an unused encrypted copy can be rebuilt from the sidecar.
Tomboy has no managed attachment store. Nextcloud owns its published payloads
on the server and its locally sealed partial downloads are marked from the
WebDAV revision metadata. Iris/XMPP also marks its durable Jingle publications,
including inactive nodes and any verified replica recorded by those
publications. The installed provider can read these roots with synchronization
disabled. Desktop plugins expose an offline registration entry point,
`anykeepRegisterMediaRoots`, loaded without creating plugin instances; bundled
plugins call the same registration routines directly. Collection makes no note
or attachment requests to either server.

Copies of live references retain a process-local lease through editors,
undo/redo, clipboard, playback, imports, publication, transfers and
backup/restore jobs. Portable backups and restore staging contain their own
media payloads. The application holds an exclusive profile lock. A lease
introducing a new local identity, a new remote descriptor, or a manifest
transaction invalidates a concurrent pass before its next unlink. Repeated
reads of already leased local identities do not invalidate a pass. The store
holds the fence for one unlink at a time. Each pass has its own temporary mark
set; the app keeps no reference counts on disk.

Startup, permanent deletion and **Clean up unused media** in General settings
all use the same policy. Only unreferenced files whose modification time is
older than 24 hours qualify. This is a file-age safeguard, not a 24-hour delay
after the last reference disappears. The worker retries when ownership changes
and checks again when recent files age out of the safeguard. The reported size sums only successfully removed
files. Managed blobs are authenticated before removal. Unreadable manifests,
unavailable keys and unrecognized publication stores block collection. If a
partial-download identity cannot be interpreted, the partial cache is retained.
The store leaves external files and paths reached through symbolic links alone.

### Shared media list and viewer

`MediaListModel` is an ordered, source-independent snapshot of media descriptors,
opaque selection tokens, and local availability. The ownership inspector
adapts its existing rows to this model and exposes it; it does not open,
decode, navigate, or export media. The note editor supplies attachments in
document order. A future media catalogue or search can supply another list
without extending the viewer or the garbage collector.

`MediaViewer` takes the model and the selected row, owns a stable snapshot for
the window, and changes the current media without recreating the window.
It borrows the existing `MediaPlaybackSession` and range resolver for audio/video,
and uses `LocalMediaImageProvider` for local images. Fully available local
sources take precedence over a live range resolver; incomplete remote media
can use the existing streaming path. No plaintext preview file is created.
Non-media attachments use the existing platform opener. Only the currently
presented source needs a new lease; GC snapshots remain unretained.

Save As is an independent local copy using the shared authenticated writer
and platform file actions (desktop dialog or Android SAF). The viewer does
not mutate notes or ownership, and the desktop note's existing move-out option
remains separate. A snapshot's local availability is refreshed by its source;
the export revalidates the actual data when requested.

## Filenames and export

`originalName` is preserved as metadata after Unicode validation and a length
limit. It is never trusted as a path. `portableName` is generated for the Markdown
URI and filesystem materialization by:

- removing control characters and path separators;
- replacing Windows-reserved characters;
- rejecting `.` and `..`;
- handling reserved device names such as `CON`, `PRN`, `AUX`, and `NUL`;
- removing trailing spaces and periods;
- bounding the encoded filename length while preserving the extension;
- resolving collisions with deterministic numeric suffixes.

PTF, Tomboy, and similar file-oriented stores may materialize attachments in a
sidecar directory named after the note. This is a storage adapter representation,
not AnyKeep's internal ownership model:

```text
note.ptf
note/
  project-budget.xlsx
  IMG_142315.png
```

The adapter converts `anykeep-media:` URIs to relative paths on export and performs
the inverse import into `LocalMediaStore` on load.

## Audio recording and playback

AnyKeep requests AAC-LC in an M4A/MP4 container, mono, 48 kHz, 64 kbit/s average
bit rate. The recorder is exposed only when the active Qt Multimedia backend can
resolve that codec/container pair; it does not silently fall back to a
platform-specific container.

Native encoders require a seekable output file. Recording therefore uses a
short-lived owner-only temporary directory, imports the finished encoded bytes
into `LocalMediaStore`, and removes the temporary plaintext file immediately
after import. Normal playback decrypts the immutable blob into a seekable
`QBuffer` and supplies it to `QMediaPlayer`; no persistent plaintext playback
copy is created.

Audio is a first-class structural block. Its `anykeep-media:` URI participates in
manifest pruning, undo/redo, internal copy/paste, cross-note attachment cloning,
and PTF sidecar import/export exactly like an image URI.

## Remote backend boundary

The local media model is independent of the remote transport. Each remote storage
adapter maps a `MediaReference` and local plaintext stream to its native object and
stores the resulting remote metadata in its own manifest.

```mermaid
flowchart LR
    MAN["MediaReference"] --> API["Remote media backend boundary"]
    LOCAL["LocalMediaStore stream"] --> API
    API --> XMPP["XMPP candidate:<br/>XEP-0447 metadata and sources"]
    API --> NC["Nextcloud object/file"]
    API --> OTHER["Other storage-specific transport"]
```

### Nextcloud interoperability policy (planned backend)

Nextcloud is a deliberately **non-E2EE** backend so native Nextcloud Notes
clients can read and edit notes and media. Notes bodies remain ordinary
Markdown; attachment bytes must be uploaded as native, server-readable files,
not as AnyKeep/XMPP encrypted transport payloads. Use HTTPS in transit; remote
storage protection/access control belongs to Nextcloud. Locally, the normal
AnyKeep encrypted draft, cache and `LocalMediaStore` representations are
unchanged. Decryption happens inside the provider adapter before HTTPS upload.

Keep `anykeep-media:` UUIDs as the canonical logical document identity in
AnyKeep's durable drafts. Map those identities to native relative Markdown
links and files when publishing, and back to `MediaReference` on import.
Do not expose internal UUID URLs without a native readable file target.
Plan for attachment path changes during category moves, deduplication, cleanup
and crash-safe publication. Large uploads should use WebDAV/chunked upload,
and ranged playback should use the same shared media stream abstraction when
WebDAV HTTP Range is supported. Notes attachment endpoints, file layout,
WebDAV behavior and API versions must be detected and verified against a
real server, including edits made by native Notes clients.

The Nextcloud worker implements Notes v1.4 attachment APIs as compatibility
primitives, WebDAV chunked-v2 uploads, and bounded HTTP Range requests.
The storage's existing-note async publication path uses the **web-native**
`.attachments.<noteId>/` directory, not Notes 5.0.2's legacy REST
attachment upload target. On that older Notes version, attachment REST uploads
are siblings of the Markdown document and become inaccessible after a
category move; the real-server regression test reproduces this 404. The
web-native per-note directory follows the moved note (verified by live test).

Before a Markdown update the adapter checks its known ETag and
authenticates the local `MediaSource` through bounded worker-thread
`MediaStream` reads (without allocating a whole-file plaintext buffer).
The preflight keeps only a `MediaReference`, size and SHA-256. A second
checksum check before transmission protects against source changes.
WebDAV chunked-v2 stages the bytes using atomic MOVE (no overwrite),
and verification compares HTTP Range chunks to the authenticated source,
rather than holding either complete file in RAM. A previously verified receipt can be reused; a file
changed by another client causes a conflict, not an overwrite. The server
receives standard relative Markdown URLs; the local note retains stable
`anykeep-media:` links and remote path receipts. On another device,
`loadNoteAsync()` imports bounded web-native or legacy flat relative files
into encrypted `LocalMediaStore` without altering remote Markdown.
Category moves block legacy/unknown relative links rather than breaking
them; the move response preserves matching canonical local media manifests.

This is **partial** and not yet a supported editor workflow:
`NextcloudStorage::supportsMedia()` remains false. The initial new-note
creation/recovery transaction exists, but fully automatic resolution of
an ambiguous, undiscoverable POST, full cross-device hydration,
progressive playback, zero-byte attachment support, remote-only manifests,
reference-aware cleanup, safe migration of legacy sibling links before
moves, and multi-device/native-client end-to-end verification still
need implementation. An interrupted update can leave remote staged orphans;
it must never delete the local durable draft or its blob.

The intended publication transaction is:

1. Resolve every referenced `MediaReference` from the durable draft and
   `LocalMediaStore`. Reject missing or changed external-file sources.
2. Create or identify the remote note and native attachment directory; stage
   each plaintext file over HTTPS, using the Notes attachment API or chunked
   WebDAV as appropriate. Verify the remote object and retain its native path
   and checksum in provider-specific metadata.
3. Rewrite **only** media link targets to safe relative native URLs. Update
   the ordinary Markdown body using the current ETag. A 412 conflict or
   interrupted upload must preserve the original draft and local blobs.
4. Commit the remote cache manifest and clear the draft only after the body
   and all referenced files have been confirmed. Failed staged uploads become
   cleanup candidates, never grounds for dropping a draft.

On another device, import native links without rewriting the server note:
construct stable local references and remote-only metadata, then hydrate
asynchronously on demand with checked WebDAV ranges. Progressive playback
must support cancellation, partial-cache validation and retries without
fetching the entire file. Category moves must rebase/relocate native links
without breaking old clients; deletion must use a delayed, reference-aware
cleanup pass rather than immediately deleting potentially shared files.
Test native-client edits, interrupted publication, conflict recovery, stale
remote paths, category moves, zero-byte and large attachments, and multi-device
rehydration before enabling the capability. This policy is independent of the
XMPP E2EE transport described below.

#### Recoverable Nextcloud Notes media creation

The Nextcloud adapter assigns new server note IDs through a two-phase
transaction. A durable `DraftRecord.id` becomes an opaque publication UUID.
The worker records a create-attempt tombstone (scoped by hashed server and
account) before issuing POST, and creates only a temporary Markdown note
with a marker. If the server response is ambiguous, the next attempt
must discover that exact marker before any file staging or final Markdown
write; it must **not issue a second POST**. Once known, the server ID remains
in the journal so retries after a crash or lost final PUT acknowledgment can
validate the native Markdown and content-addressed WebDAV files without
duplicate notes. Native-client edits to the placeholder are conflicts.

The draft and its encrypted local media are not cleared until the storage
save acknowledges publication. Journal state does not contain note plaintext
or credentials. Ambiguous POSTs that never become discoverable remain
fail-closed and may need manual reconciliation; remote placeholders and
orphan staging objects cannot be garbage-collected safely yet. Do not
enable `supportsMedia()` before this and remote-only hydration/cleanup
are exercised end-to-end on multiple clients.

#### Nextcloud remote-only WebDAV media (first stage)

For remote-native attachments larger than the eager import budget, a bounded
one-byte WebDAV Range probe discovers the byte length and strong/pinnable
opaque ETag. `loadNoteAsync()` returns stable `anykeep-media:` references
with account-scoped identity, note ID, category and safe relative path, but
does not materialize a 20 MiB+ video into plaintext RAM or touch encrypted
local disk. The shared `MediaRangeService`/Qt multimedia HTTP bridge
issues on-demand Range requests on the Nextcloud worker; each segment uses
the discovered `If-Match` ETag and the expected total byte length.
Changing the configured account invalidates the resolver. No remote URL
with credentials is inserted into document content.

The ranged bridge now uses **`MediaPartialChunkCache`**, extracted from
the XMPP media implementation as a provider-neutral record store. Currently,
`IrisMediaSync` validates and stores opaque XMPP wire-encrypted records in
its existing numeric cache paths. The Nextcloud adapter uses the same record
store in locally sealed mode: a missing byte range hydrates its containing
1 MiB chunk, writes it via `SecureEnvelope` with the local media master key
and revision/index-bound AAD, then serves authenticated plaintext to the
existing local HTTP bridge. Subsequent seeks and process restarts verify
the cached chunk without requesting WebDAV again. Corrupted records
are removed and re-fetched from the same pinned ETag. Durable authenticated
plaintext-byte progress is reported through `MediaSyncService`; transient
wire transfer bytes are not counted.

For the planned shared partial-cache namespace there is **no requirement to
migrate older XMPP partial-cache files** from nightly builds. They are
re-downloadable cache, so a changed/incompatible format or location is a
cache miss followed by remote resynchronization, never a reason to remove
notes, managed blobs, local media originals or attachment manifests. See
[shared range pipeline proposal](media-range-pipeline.md).

Nextcloud does not encrypt server-side bytes: native Notes clients continue
to see ordinary Markdown and WebDAV files. Unlike XMPP, server-side
WebDAV ETags and TLS ensure revision consistency and transport security,
but do not provide an independent end-to-end signed file checksum.
The partial-media cache is deliberately separate from complete managed
`AKMC` blobs because a partial file has no authenticated complete
content fingerprint yet.

Remaining work: fully proactive prefetch, eviction, cancellation under
rapid account changes, multi-device/native-client verification and safe
orphan cleanup. `supportsMedia()` must stay disabled until the complete
lifecycle is validated.

### XMPP implementation

The Iris backend maps every XMPP attachment to
[XEP-0447: Stateless File Sharing](https://xmpp.org/extensions/xep-0447.html).
XEP-0446 metadata describes the plaintext file. The payload itself is encrypted
once with [XEP-0448](https://xmpp.org/extensions/xep-0448.html), using
AES-256-GCM, and every transport source serves those identical ciphertext
bytes.

```mermaid
flowchart TD
    LOCAL["LocalMediaStore plaintext"]
    ESFS["XEP-0448 AES-256-GCM<br/>ciphertext + SHA-256"]
    CATALOG["Private persistent PEP catalog<br/>XEP-0358 offers"]
    HTTP["XEP-0363 HTTP Upload<br/>optional store-and-forward source"]
    JP["Current installation's<br/>XEP-0358 offer"]
    JFT["XEP-0234 Jingle File Transfer"]
    TRANSPORT["IBB / S5B / WebRTC DataChannel / other Jingle transport"]
    NOTE["Encrypted Private Notes content record<br/>XEP-0447 descriptor + key/IV"]

    LOCAL --> ESFS
    ESFS --> CATALOG
    ESFS --> HTTP
    CATALOG --> JP --> JFT --> TRANSPORT
    ESFS --> NOTE
```

HTTP Upload is optional. Durability comes from the private persistent catalog
of Jingle offers and from allowing every installation that has verified and
stored the ciphertext to become another provider. Each offer is a direct
XEP-0358 item identified by an opaque UUID and a stable full resource JID. On
save, an unchanged attachment reuses its XEP-0448 key/IV and existing HTTP URL,
if any, while publishing the current installation's offer for those exact
ciphertext bytes.

Serving requires more than the note's embedded descriptor. Before publishing,
the Iris backend persists an encrypted local capability containing the blob
identity, key, IV, cipher size, and cipher hash. After restart that capability
is unverified. Iris checks its exact PubSub item before allowing the factory to
serve; an early XEP-0358 `<start/>` waits for this synchronization. A remote
retract or confirmed absence disables the capability without resurrecting the
item from disk. Opening a note is a separate application request: while online,
AnyKeep asynchronously checks the offers for its fully available local media.
A successful matching lookup confirms the existing offer; confirmed absence
allows publishing an offer for the same encrypted representation. A timeout or
mismatched descriptor never authorizes replacement. The note itself and its
media encryption parameters are not rewritten. A complete chunk cache is
revalidated in bounded batches and can serve its original wire records without
a second plaintext file. Offline opening skips publication checks.

The XEP-0448 key, IV, ciphertext hash, optional URL, and embedded Jingle
reference are stored inside the already authenticated and encrypted Private
Notes content record. Consequently an untrusted HTTP server, IBB/S5B proxy path, or other
transport sees only ciphertext. WebRTC/DTLS may provide transport security as
well, but AnyKeep does not depend on that for attachment E2E confidentiality.
This is why the attachment layer does not use `EncryptionController::DataStream`
or XEP-0391/JET in the current profile: doing so would create a second,
transport-specific encryption identity and would not cover every source with
the same bytes.

On receive, AnyKeep tries the embedded offer and then every catalog offer from
the same bare JID whose ciphertext size and SHA-256 match. Failed negotiation,
transfer, or integrity validation advances to the next provider; an HTTP URL,
when present, is the final fallback. Before installing an attachment locally it
verifies ciphertext SHA-256, authenticates XEP-0448 decryption, and verifies the
plaintext size and SHA-256 from XEP-0446 metadata. A successful downloader
persists and publishes its own serving capability, so the original provider
does not remain a single point of availability.
The first implementation hydrates all attachments when a specific note is explicitly opened;
background index/body warming does not download media. Lazy hydration of large arbitrary
attachments can be added later together with a remote-only media-reference state.

The Private Notes attachment UUID is stable and independent of source lifetime.
It is both the XEP-0447 `file-sharing` ID and the identity used by
`anykeep-media:` Markdown URIs. Changing a Jingle publication or HTTP source
therefore does not rewrite the note body.

Network encryption is streamed through Iris `QIODevice` adapters. The current
`LocalMediaStore`, however, still decrypts its at-rest SecureEnvelope into a
`QByteArray`; eliminating that remaining plaintext-in-memory copy requires a
separate streaming format for the local encrypted blob store rather than a
Jingle or XEP-0448 change.

## Unified media blocks and progressive media

For concrete video poster extraction, derived sidecar ownership, small encrypted
thumbnails, optional XEP-0264/BoB interoperability, and the empty-video-card UI
fallback, see [video poster design](media-video-poster-design.md).

Images, audio and video share one media-block architecture. The editor does not
require the user to choose the media kind before import. A single **Insert media**
action accepts supported image/audio/video inputs; probing validates the actual
media type and extracts capabilities and lightweight metadata. **Attach file**
remains a separate semantic action for cases where the user intentionally wants
a file attachment rather than an inline media presentation.

The rendered block is capability-driven rather than implemented as three
independent widgets. Typical capabilities include `hasVisual`, `hasTimeline`,
`hasAudio`, `hasPoster`, `canTranscribe`, and `canExtractFrame`. An image normally
has visual content without a timeline. Audio has a timeline and audio stream and
may also have embedded cover artwork. Video has visual content and a timeline and
may also have an audio stream. The same player controller, seek UI, transcription
action, media selection, transfer, cache and streaming code are reused according
to those capabilities. Controls which do not apply are simply absent. A paused
video frame may be promoted to poster/derived image data; embedded audio artwork
uses the same poster path.

The structural model should converge on a first-class `Media` block rather than
per-format Image/Audio/Video implementations. Existing Markdown remains
backward-compatible: legacy image syntax and AnyKeep audio/video HTML forms are
accepted and projected into the unified block. Runtime behavior is determined
from the validated media manifest rather than from tag spelling alone.

Import probes lightweight metadata before publication: validated MIME/container
information, dimensions when visual, duration when timed, stream capabilities,
and available artwork. Video thumbnail extraction uses the first useful decodable
frame rather than blindly requiring frame zero. Embedded artwork and generated
thumbnails are derived poster/cache state rather than part of the Markdown body.

The inactive media block displays visual content or poster, title and duration as
applicable without constructing a decoder for the full media. Playback resources
are created on demand and released when no longer needed. Explicit user
presentation choices such as resized visual dimensions remain presentation
metadata and are serialized only when required.

### Media state boundaries

The unified block deliberately separates five kinds of state:

1. **Identity and ownership** — `MediaReference.id`, blob identity, filename, MIME,
   size/checksum and remote source metadata. This is persistent manifest state.
2. **Probed media metadata** — duration, pixel dimensions, stream presence and
   other bounded facts extracted from the media. These facts are persistent and
   synchronize with the descriptor so another installation can lay out the note
   before hydrating the full payload.
3. **Derived visual cache** — embedded artwork, generated thumbnails and selected
   poster frames. These are reproducible cache objects addressed independently
   from the original blob. Losing them must not make the note invalid.
4. **Presentation state** — user choices such as explicit rendered width/alignment
   and a chosen poster/frame. This belongs to the document representation when it
   changes how the author intended the note to look.
5. **Runtime playback state** — current position, buffering, active decoder and
   transient extracted frame. This is session state and is never serialized into
   the note merely because playback occurred.

`MediaCapabilities` is derived from validated MIME plus probing; it is not an
authoritative user-editable bitmask. A useful conceptual shape is:

```cpp
struct MediaMetadata {
    qint64 durationMs = 0;
    QSize pixelSize;
    bool hasAudio = false;
    bool hasVideo = false;
    bool hasEmbeddedArtwork = false;
};

struct MediaCapabilities {
    bool hasVisual = false;
    bool hasTimeline = false;
    bool hasAudio = false;
    bool hasPoster = false;
    bool canTranscribe = false;
    bool canExtractFrame = false;
};
```

Unknown or partially hydrated media is valid. Capabilities may become richer
after probing or hydration, but code must not infer that a filename extension is
proof of a decoder stream. The validated descriptor is authoritative.

### Import and presentation flow

```text
Insert media
    |
    v
picker / drop / paste
    |
    v
bounded probe -> validated MIME + metadata + artwork
    |
    +--> managed immutable blob
    +--> or encrypted local locator + verified external chunks
    +--> derived poster/artwork cache
    |
    v
MediaReference + synchronized metadata
    |
    v
MediaBlock -> capability-driven controls
```

Desktop and mobile platform adapters may use different pickers, but both feed the
same import/probe API. Drag/drop and paste use that API too. There must not be a
desktop-only video insertion path.

### Shared playback and media actions

`MediaPlaybackController` is an editor adapter over application-owned
`MediaPlaybackSession` instances. Sessions are keyed by the attachment and exact
content/source descriptor, own the player, stream and range URL, and have explicit
QObject borrower leases. Repeated acquisition by one borrower is idempotent;
returning the final lease releases decoder/network resources and schedules
session deletion. Audio and video share the same playback behavior.

An editor borrows its currently selected session. Changing source or closing the
final note view returns that lease. A separate video window borrows the same
session and owns an independent QML engine, so neither the editor nor its QML
engine must remain alive. Opening another media item in the note does not retarget
the independent window. Windows do not acquire editor/document leases or delay
routing/publication on note close. Video outputs form a stack: the most recently
attached presentation receives the player output, and detaching it restores the
previous surviving presentation. Closing fullscreen restores its inline output.
Seeking, buffering, duration and errors live in the session, never the document.

Speech-to-text is an action on `canTranscribe`, not on an Audio block type. The
transcription boundary receives the media source and lets the backend extract or
decode the audio stream as necessary. Likewise, frame extraction is an action on
`canExtractFrame`; a paused/current frame may be saved as the poster or inserted
as a new image media item without mutating the immutable original blob.

Image-specific editing remains capability-driven presentation: resize/alignment
is available when `hasVisual`; timeline controls appear only for `hasTimeline`;
play/pause only when the item is playable. This keeps one block component without
forcing irrelevant controls onto static images.

### Metadata-first synchronization

A note containing large media must not wait for the complete media payload
before the note itself becomes visible on another installation. Note
publication/synchronization publishes the document and its media descriptors
first: stable attachment identity, MIME type, plaintext size/integrity metadata,
video dimensions/duration, thumbnail metadata, and available remote sources.
The receiving installation can therefore render the complete note structure and
video poster immediately while the video bytes remain remote.

Media payload availability has its own asynchronous state. Publication/recovery
must distinguish "the note and media descriptor are durable" from "every byte
has been replicated to every provider". A large upload or download must not
hold the editor or ordinary note synchronization open unnecessarily. Backend
durability rules may still require at least one confirmed remote source before a
new local-only blob can be considered safely published.

### Ranged playback and stream-through cache

Large media is consumed through a random-access streaming abstraction rather
than `LocalMediaStore::data()`. Conceptually:

```text
MediaBlock / shared QMediaPlayer
        |
        v
seekable MediaStream / QIODevice
        |
        v
MediaSource / verified available bytes
        |
        v
ranged local cache
        |
        +---- local verified chunks
        |
        +---- async range fetcher
                 +---- Jingle FT ranges
                 +---- HTTP Range
                 +---- future backend-specific range provider
```

A read is satisfied from verified local data when possible. Managed encrypted
blobs currently use the transitional whole-object source; filesystem references
already provide verified fixed-size random-access chunks without copying the
payload into AnyKeep storage. Missing remote ranges are requested asynchronously
by a transport-facing range fetcher and, after authentication, are installed
into the same local cache. `MediaSource::read()` does not perform a blocking
network request; it exposes bytes that are already locally available and
verified according to that source's integrity policy. Streaming and downloading
are therefore one operation with different demand patterns rather than separate
copies of the media.

Sequential playback prioritizes ranges immediately ahead of the decoder. A seek
reprioritizes the required range instead of waiting for the complete object.
Containers designed for progressive playback (for example fast-start MP4) can
start as soon as their required metadata and initial samples are available.
When a container needs metadata near the end of the object, the range scheduler can request that range independently.

The Iris backend uses negotiated `Range { offset, length }` requests for finite
uncached gaps. With Iris 1.1.3, one storage-owned job continues synchronizing the
whole encrypted chunk representation while playback changes its priority. On
shared transports, successive gaps use `content-add` in the existing BUNDLE;
the previous content drains its partial chunk before removal, and completed
content defers its receipt until the successor is accepted and connected.
Authenticated cached islands are skipped, and earlier gaps are filled after the
tail. Only complete, authenticated records enter the persistent range cache.
HTTP sources use byte-range requests when the
server supports them. A backend/source that cannot serve ranges remains valid,
but playback may have to wait for sufficient sequential hydration.

### Chunked authenticated encryption

Random access must preserve the existing end-to-end integrity guarantees.
Serving byte ranges of one monolithic authenticated-encryption message is not
sufficient: plaintext must never be exposed before the corresponding
authentication unit has been verified.

Large streamable blobs therefore require independently authenticated chunks (or
an equivalent seekable authenticated-encryption construction). Each chunk has a
well-defined plaintext range and authenticated ciphertext representation, so a
MediaStream can map requested plaintext offsets to the minimum remote ciphertext
ranges, verify them independently, and expose only verified plaintext. The
manifest/encrypted descriptor must authenticate the chunking parameters and
whole-object identity.

This is a media-layer property, not a video-specific XMPP feature. The same
ranged source/cache abstraction should later support large audio, document
previews, and arbitrary large attachments. Small media may continue to use the
existing whole-blob `QByteArray` path where that is simpler and bounded.

The current XEP-0448 whole-object representation must therefore be treated as
the non-random-access profile until a compatible chunked/seekable encrypted
representation is defined. Jingle `<range/>` support alone does not make a
monolithic AES-GCM object safely seekable.

For the proposed cross-plugin download coordinator, cancellation propagation,
single-flight chunk coalescing, scheduling policy, and integrity boundaries, see
[Shared remote-media range pipeline](media-range-pipeline.md). This is a
future design, not part of PR #155.

## Failure and security rules

- Validate declared size, MIME type, decoded dimensions, and integrity digest.
- Enforce configurable per-file and aggregate limits before allocation or decode.
- Stream large files; do not require a complete plaintext copy in memory.
- Treat SVG, HTML, PDF, and active document formats as untrusted input.
- Never resolve attachment names as relative or absolute input paths.
- Do not automatically open downloaded attachments in external applications.
- Authenticate the encrypted envelope before exposing any plaintext.
- Keep the draft until both note and required attachment publication are confirmed.
- Do not delete remote media merely because one local reference disappeared; the
  remote backend must apply its revision and ownership rules.

## Implementation stages

1. Add `MediaReference`, URI parsing, filename normalization, and Markdown
   rendering hooks.
2. Implement encrypted immutable `LocalMediaStore` and its tests.
3. Add media manifests to draft and remote-cache payload versions.
4. Implement insertion, preview, export, and safe external opening.
5. Add mark-and-sweep collection with a grace period.
6. Implement PTF/Tomboy sidecar adapters.
7. Implement the XMPP mapping with XEP-0447/XEP-0448, XEP-0363, and XEP-0358/Jingle.
8. Unify image/audio/video as capability-driven media blocks; add one media-import
   action, probing, poster/artwork extraction, duration/dimensions, shared playback
   and transcription surfaces, while retaining backward-compatible Markdown.
9. Introduce the ranged `MediaStream`/remote-source boundary and stream-through
   cache; support verified external-file references without duplicating payloads,
   and make the managed encrypted media store itself streaming for very large
   files.
10. Define a chunked/seekable authenticated representation for large media and
    map XMPP Jingle FT ranges and HTTP Range onto it.
11. Define transports independently for other remote-storage plugins.


Each timed-media session owns one player. Video presentation lazily attaches an
inline Qt Multimedia output and switches that session's player to a dedicated
OS-fullscreen output while fullscreen is active. The session carries the last
frame across output changes while playback is paused. Probing and poster
extraction belong to the derived cache. Playback must not write frame-by-frame
state into storage.

The mobile shell keeps the screen awake while foreground video is playing and
clears this request on pause or navigation. When the application becomes hidden
or suspended, local playback pauses; remote playback releases the decoder's
HTTP connection while retaining its source and position. Play reopens the
remote source at that position, allowing storage to reuse verified cache chunks
and recover from a lost XMPP session. Unlocking does not automatically resume
playback. These transitions do not alter note metadata or delete media caches.

Integration guardrails:

- editor/model code uses symbolic `NoteBlockType.Media` / `NoteBlockType.Attachment`; QML must not depend on numeric enum values;
- Qt Multimedia remains optional for the shared desktop editor. `MediaBlock.qml` therefore does not import it directly; the lazy video surface owns that import and is instantiated only when playback support is available;
- replacing a playback source detaches the old `QIODevice` from `QMediaPlayer` before destroying it;
- derived posters are cache artifacts produced by an explicit probe/extraction path, never persisted once per decoded playback frame;
- external-file locators and chunk fingerprints are encrypted local source-registry state and must never be serialized into portable `MediaReference` or remote media descriptors.


## Local-only synchronization observability

`MediaSyncService` is a provider-independent observation interface for
durably available media content on **this installation**. Providers publish
`MediaSyncSnapshot` values in *plaintext file bytes*, and the shared
`MediaSyncController` watches only the media referenced by a live
`NoteEditor`. Its lifecycle follows the canonical editor; changing/removing
media drops watchers without changing the note model. Media sync state is
never serialized into note bodies, manifests, undo/redo history, drafts or
remote metadata. A local managed blob is immediately complete.

`IrisMediaSync` owns retrieval. A chunk contributes plaintext bytes to the
snapshot only after AES-GCM authentication and successful atomic `QSaveFile`
commit, including the shorter final record. Its startup scan revalidates
previously saved encrypted records. Playback seeking only changes Jingle
transfer priority and never increments already-accounted bytes; range
completion or decoder EOF do not signify full offline availability. Connection
loss reports waiting, not an active transfer. Verified bytes survive temporary
network failures and restart.

A chunked synchronization job resolves both the note's embedded Jingle offers
and the live private publication catalog. It keeps a working source stable,
selects an online alternative when the current publisher disappears, and tries
another available source when a handover stalls or a transfer fails. Catalog
offers arriving after presence wake the same job; verified records and pending
readers survive the switch. An offline original is not a reason to wait while
another advertised copy is reachable.

When the complete ciphertext SHA-256 is known, catalog candidates must match
that hash and wire size. For `hash-used` chunked offers, the same account,
attachment URI, wire size and SHA-256 support identify candidates. These are
only discovery hints: every incoming record still has to authenticate with the
original encrypted descriptor before it can be cached or returned to a reader.

Playback source identity has its own Qt notification. Changes to video sinks,
frames, position or loading state do not invalidate the source binding that
creates the QML video surface.

For an open note the controller forms unique immutable media identities
from content fingerprints, sums their `verifiedBytes` and `totalBytes`
and divides these **byte totals**, not per-file percentages. Repeated
references are counted once. The four states — waiting/paused, actively
transferring, error and complete — drive the same themed circular QML
indicator in the desktop toolbar, Android header, image/video alignment
controls and audio player strip. Progress is the arc fraction; only actual
transfer animates its rotation. No quantities are displayed. Distinct
pause/transfer/error/check center glyphs and accessibility text distinguish
states without relying on color.

The local HTTP Range adapter distinguishes the first read of a GET from its
64 KiB continuation reads. Only the first read may reprioritize Jingle
synchronization. A previous decoder connection may still drain buffered data
after a seek; its continuation reads remain valid consumers of the cache but
cannot cancel the content selected by the newer GET. Resolvers using the
original reader signature retain their existing data-delivery behavior.
Rapid seeks keep the latest priority while a previous content is closing;
another BUNDLE extension waits until that removal/receipt has completed, so
the peer does not invalidate an in-flight offer by retiring an older member.

The progressive Jingle chunked representation is the source of verified
partial progress. Legacy single-object and HTTP-only transports currently
have no per-record durable progress feed; locally materialized files can
still report completion. Extending the provider-neutral observation
contract to other storage backends requires no changes to the shared UI.

## Android incoming documents and shares

The platform adapter queues content URI descriptors without reading provider
data on the UI thread. The same worker import coordinator handles the Android
picker and incoming shares. An original can be kept in place only when a
durable ordinary shared-storage path can be independently opened and verified
against the descriptor; otherwise copy into the encrypted store. Copying
uses the common `LocalMediaStore::importSource` opening factory: a bounded
fingerprint pass followed (for new content) by a bounded authenticated
chunk-writing pass into a QSaveFile. No full plaintext staging or file-sized
buffer is required. The writing pass verifies the content identity before
commit; a canceled or failed import never installs a partial blob. The
returned attachment references retain leases until the document checkpoints.
