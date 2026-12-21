# XMPP Private Notes plugin

`xmpppubsub` is an encrypted AnyKeep storage backend. It synchronizes Markdown
notes between AnyKeep installations through the user's XMPP account using
private persistent PEP nodes.

The implemented wire protocol is documented separately in
[Private Encrypted Notes over XMPP](PROTOXEP.md). That document is a ProtoXEP
and implementation specification, not an XSF-assigned XEP. Cross-language
encoder/decoder instructions, fixed vectors and the Rust smoke test are in the
[interoperability guide](INTEROPERABILITY.md).

The cross-storage attachment model is documented in
[Media storage architecture](../../docs/media-storage-architecture.md). The Iris
backend implements the XMPP mapping with XEP-0447/XEP-0448,
XEP-0358/XEP-0234 direct Jingle sources, and optional XEP-0363 HTTP sources.

The XMPP server stores encrypted note records and routes synchronization
events. Note plaintext and the AnyKeep storage master key are not published to
PEP. OMEMO is used to authenticate the user's AnyKeep devices and to transport
the storage key during device onboarding.

## Capabilities

- creates and verifies private persistent PEP nodes;
- stores the encrypted note index and content in separate nodes;
- lists notes in batches using backend-specific item-ID discovery with a direct PubSub fallback;
- creates, loads, updates, and retracts notes asynchronously;
- publishes encrypted media attachments through a persistent private catalog
  of direct Jingle offers, optionally adds an HTTP source, and verifies
  ciphertext and plaintext hashes when receiving them;
- restores Jingle serving capabilities from an encrypted local cache, but
  activates them only after their exact PubSub items have been verified;
- propagates publish, retract, purge, and node invalidation events;
- detects optimistic revision conflicts before publishing an update;
- keeps note publication and deletion operations in an encrypted persistent
  outbox and retries transient failures with exponential backoff;
- discovers the account's OMEMO devices and displays their fingerprints;
- repairs incomplete own-device OMEMO bundles produced after pre-key use;
- establishes trust between two own AnyKeep devices and transfers the storage
  key over an OMEMO-protected IQ;
- verifies recovered notes without rewriting records already using the selected
  key, and can migrate other-key records to that canonical key;
- requires TLS and does not ignore certificate errors.

## Building

The plugin is available on Linux/Unix, macOS, Windows, and Android. The XMPP
implementation is selected at configure time with `ANYKEEP_XMPP_BACKEND`:

- `QXMPP` (alternative backend) requires QXmpp 1.11 or newer, its matching OMEMO library,
  and QCoro Core for the selected Qt major version;
- `IRIS` (default) prefers an installed Iris CMake package exposing `Iris::Iris`. If no
  suitable system package exists, `ANYKEEP_BUILD_BUNDLED_IRIS=ON` enables the
  pinned FetchContent fallback. The fallback is enabled by default on Android,
  Windows, and macOS and disabled by default on Linux/Unix. When QCA itself is
  bundled, AnyKeep deliberately does not use a system Iris so both AnyKeep and
  Iris consume the same bundled QCA runtime.

Both backends require Qt Network and Qt XML. Configure the default Iris build
normally:

```sh
cmake -S . -B build
cmake --build build
```

Select QXmpp explicitly if needed:

```sh
cmake -S . -B build-qxmpp -DANYKEEP_XMPP_BACKEND=QXMPP
cmake --build build-qxmpp
```

The bundled Iris build uses AnyKeep's source-controlled upstream commit pin;
`ANYKEEP_IRIS_GIT_TAG` can override that revision. For Iris development, point
AnyKeep at a local checkout instead; `ANYKEEP_IRIS_SOURCE_DIR` explicitly
overrides an installed Iris:

```sh
cmake -S . -B build-iris \
  -DANYKEEP_XMPP_BACKEND=IRIS \
  -DANYKEEP_IRIS_SOURCE_DIR=/path/to/iris
```

A local checkout is never modified by AnyKeep; it is built as-is.

Disable it explicitly when building without the XMPP dependencies:

```sh
cmake -S . -B build -DANYKEEP_PLUGIN_ENABLE_xmpppubsub=OFF
```

The CMake cache option is named `ANYKEEP_PLUGIN_ENABLE_xmpppubsub`. Dependency
detection controls its default value. Explicitly forcing it to `ON` while a
required package is unavailable produces a normal CMake target/dependency
error.

On Debian/Ubuntu the Qt 6 build uses, among the usual Qt development packages,
`libqxmppqt6-dev` (including the matching OMEMO CMake target) and
`qcoro-qt6-dev`. Package names may differ in other releases and distributions.

## Configuration

Open AnyKeep's plugin settings and configure **XMPP Private Notes**:

1. enter the bare JID and password;
2. optionally override the host and port;
3. keep a distinct resource for every installation (AnyKeep generates one from
   a stable installation UUID);
4. create/import a storage key, or obtain it from another trusted AnyKeep device;
5. apply the configuration and inspect the OMEMO device list.

The default base node is `urn:xmpp:private-notes:0`; the final `0` identifies
the initial experimental protocol version. It expands to:

- `urn:xmpp:private-notes:0:index` — encrypted title, tags, optional folder
  path, timestamp, format, index revision, parent revision, and origin;
- `urn:xmpp:private-notes:0:content` — encrypted note body bound to the same
  note ID and content revision. Folder changes and manual reordering publish a
  fresh index while keeping the existing body revision through a required
  encrypted extension, so they do not upload the body again;
- `urn:xmpp:private-notes:0:jinglepub` — private persistent XEP-0358 offers
  for attachment ciphertext held by individual AnyKeep installations.

The same namespace is used by the outer encrypted element and authenticated
plaintext. There are no separate `wire`, `schema`, or minor-version fields. Compatible optional
extensions use their own XML namespaces; incompatible changes use a new major
namespace and new nodes.

All three nodes must be persistent, payload-delivering, and allowlist-only. The
plugin refuses to use a server that does not advertise a PEP identity and
PubSub `publish-options`.

## Chunked media synchronization

With Iris 1.1.3, a requested chunked Jingle attachment starts a backend-owned
download of the entire encrypted representation. Playback prioritizes missing
data; closing a playback HTTP request does not cancel background synchronization.
The job restores and authenticates existing cached records before planning its
next finite gap. Each received record is authenticated and committed atomically;
cached islands bound requests so previously verified chunks are not fetched again.

For a negotiated shared transport, a seek adds the nearest missing gap through
XEP-0234 `content-add` in the existing BUNDLE session. The previous content finishes
its partial chunk and pauses. It is removed only after the successor's
`content-accept` commits its BUNDLE membership and its data channel connects.
A completed gap defers its `received` receipt until this same handover succeeds.
After reaching the file tail, the job fills earlier gaps and closes the session
once all chunks and their transfer receipts have completed. A seek into a wholly
cached tail keeps the current background content running.

Both endpoints need the updated Iris/AnyKeep implementation for this behavior.
Transports without negotiated sharing use fresh publication sessions for finite
gaps. Builds using older Iris retain the previous bounded range-fetching path.
HTTP sources retain bounded Range fetching and serve as a fallback on Jingle
failure. Reconnect/shutdown cancels transport work while committed encrypted
cache records remain reusable; a later read can retry a transient failure.

## Jingle media range diagnostics

Enable the dedicated Qt logging category on both the publisher and receiver:

```sh
QT_LOGGING_RULES='anykeep.xmpp.iris.media.debug=true' anykeep
```

This traces publication/provider state transitions, incoming XEP-0358 `start`
requests, durable-capability presence and Iris registry state, session IDs,
requested byte offsets/lengths, transfer states and received byte counts.
The receiver also logs the XMPP error code, type and condition when `start`
fails. Diagnostics work independently of XML stanza logging and do not dump
media payloads, filenames or encryption keys.

Correlate both logs by `publication` and then `sid`. A rejected `start` occurs
before file-transfer range negotiation: check the publisher's
`durable-capability`, `provider-state` and `registry-state` and preceding
retraction/invalidation events. A successful start followed by an open/seek or
range failure points to the subsequent stream/transfer stage instead.

Iris confirms publication authority by comparing serialized XML. Its stream
parser retains indentation, so a server item can have different bytes while
describing the same publication. The provider normalizes generated namespaces
and compares expanded element/attribute names and content values before caching
an equivalent authoritative server descriptor. Leaf text, unknown extensions,
publisher, URI, size and hash changes remain significant. Iris still controls
resource binding and publication activation. This also applies to restored
durable capabilities; existing server items do not need to be republished.

The `content comparison` log carries `comparison-version=2`. `descriptor-matches`
compares the actual Iris cache against the server item, while
`generated-descriptor-matches` compares newly generated XML. Formatting can make
the latter false with `content-matches=true` and an active publication.

## Architecture

The storage-facing code does not depend directly on QXmpp or Iris. `XmppBackend`
is the asynchronous boundary implemented by both `XmppWorker` (QXmpp) and
`IrisXmppBackend` (Iris). The selected backend is created by
`XmppBackendFactory`; storage, retry, recovery, and UI code use the same
contract in either build.

Arguments of asynchronous backend methods are passed by value deliberately.
An implementation owns the request data after the call returns and may safely
retain it across coroutine suspension or queued callbacks. Implementations
must not replace those values with reference parameters: the caller's stack
frame is not part of the asynchronous lifetime.

```mermaid
graph TD;
    UI["AnyKeep UI and NoteManager"];
    OUTBOX["DraftManager: encrypted persistent outbox"];
    STORAGE["XmppStorage: adapter and memory cache"];
    API["XmppBackend: asynchronous backend contract"];
    QXMPP["XmppWorker: QXmpp and QCoro backend"];
    IRIS["IrisXmppBackend: Iris backend"];
    CODEC["XmppNoteCodec: AES-256-GCM envelopes"];
    OMEMO["OMEMO state and trust storage"];
    KEYCHAIN["OS keychain"];
    SERVER["XMPP server: PEP, PubSub and routing"];

    UI --> STORAGE;
    UI --> OUTBOX;
    OUTBOX --> STORAGE;
    STORAGE --> API;
    API --> QXMPP;
    API --> IRIS;
    QXMPP --> CODEC;
    IRIS --> CODEC;
    QXMPP --> OMEMO;
    IRIS --> OMEMO;
    CODEC --> SERVER;
    OMEMO --> SERVER;
    STORAGE --> KEYCHAIN;
    OMEMO --> KEYCHAIN;
```

### Component responsibilities

| Component | Responsibility |
| --- | --- |
| `XmppStorage` | AnyKeep `NoteStorage` adapter, configuration, in-memory cache, job completion, UI-facing errors |
| `XmppBackend` | backend-neutral asynchronous CRUD, lifecycle, OMEMO, audit, and key-sync contract |
| `XmppWorker` | QXmpp implementation; connection, PEP, PubSub, OMEMO, and QCoro flows |
| `IrisXmppBackend` | Iris implementation of the same lifecycle, PEP/PubSub, OMEMO, audit, key-sync, and media-transfer contract |
| `IrisJinglePublicationProvider` | encrypted local Jingle capability cache and bridge to Iris's authoritative XEP-0358 publication manager |
| `XmppPepExtension` | incoming PubSub event filtering and conversion to backend signals |
| `XmppKeySyncExtension` | `urn:xmpp:private-notes:key-sync:0` IQ parsing, request tracking, and replies |
| `XmppNoteCodec` | encryption/decryption and binding index/content records to the PubSub node and item ID |
| `XmppOmemoStorage` | encrypted persistence of local OMEMO identity, sessions, and pre-keys |
| `XmppPersistentTrustStorage` | persistent OMEMO trust decisions |
| `XmppKeyResolutionController` | UI-neutral device trust, key audit, canonical-key choice, and recovery state |
| `XmppDialogPresenter` | presents the shared QML recovery and trust flows in an active or standalone Qt Quick window |
| `XmppSyncProgress.qml` | shared progress, elapsed-time display, and bounded live log in recovery and settings |
| `DraftManager` | durable publish/delete intent, retry scheduling, and recovery after restart |

Both backends run in Qt's normal event loop. There is no dedicated XMPP thread
and no nested `QEventLoop`; the QXmpp implementation uses QCoro while the Iris
implementation composes Iris tasks and encryption jobs with queued callbacks.
XMPP is primarily I/O-bound, so a second thread is not useful here. Expensive
CPU work can be isolated later without changing the backend contract.

The recovery wizard displays progress during device trust, storage-key discovery,
index auditing, and note synchronization. Both backends report explicit stages
and processed-note counts through per-operation callbacks; unknown totals stay
indeterminate. The live log is collapsed by default, retains the last 40 events,
and supports selecting/copying its text. Its viewport is capped at 150 pixels;
the recovery content scrolls separately from the always-visible navigation
buttons on smaller windows. An elapsed-time display keeps
updating while a request is pending. Progress delivery uses the same configuration
epoch checks as completions, and controller operation generations discard late
updates after timeout, retry, completion, or closing the wizard. Progress messages
contain stages/counts, never note bodies, recovery keys, or decrypted payloads.

Recovery authenticates the index and content of every accessible note before
accepting it. Records already using the selected key are not rewritten. Only
other-key records are re-encrypted and published, content before index when both
need migration. A retry after a partial migration updates only the remaining
old-key record. Note IDs, revisions, timestamps, and preserved extensions remain
unchanged. The result and log distinguish verification without changes from
actual re-encryption.

Both backends stop normal synchronization for mixed-key and entirely foreign-key
indices and start recovery instead of hiding another client's notes. Explicit
fresh-storage mode remains an opt-out for intentionally ignored old notes.
Canonical keys are not pushed: after a completed migration, online peers refresh
on PEP events, and offline peers check the index on reconnect. Each peer obtains
the selected key through its recovery wizard from an online trusted holder;
the key owning the largest index group is preselected. Without a holder or a
recovery-key import, its installed key remains unchanged. Finish commits the key
to the keychain and backend configuration before accepting the workflow; a
failed commit stays available for retry. Both request paths explicitly reject
plaintext storage-key replies.

Concurrent storage requests share a single backend preparation attempt. Login,
OMEMO loading, PEP discovery, and node verification therefore run once even
when several load/save jobs arrive while the account is connecting. Reconnect
backoff belongs to `XmppStorage`; QXmpp's independent automatic reconnect loop
is disabled so permanent and transient errors cannot start competing retries.
Backend shutdown is terminal until an explicit `start()`; merely assigning a
configuration cannot revive stale work queued before plugin shutdown.

## Connection and initial synchronization

```mermaid
graph TD;
    START["Start or apply configuration"] --> CREDENTIALS{"XMPP JID, password and resource valid?"};
    CREDENTIALS -->|No| SETUP["Request account credentials"];
    CREDENTIALS -->|Yes| TLS["Connect with TLS and authenticate (SASL)"];
    TLS -->|Rejected| AUTHFAIL["Report XMPP authentication error"];
    TLS -->|Temporary failure| BACKOFF["Keep local outbox and retry"];
    TLS -->|Authenticated| CONNECTED["Transport online, independent of note encryption"];
    CONNECTED --> LOCAL{"Local OMEMO state key available?"};
    LOCAL -->|No| OMEMOFIX["Recover local OMEMO device state separately"];
    OMEMOFIX --> LOCAL;
    LOCAL -->|Yes| KEY{"Private-note master key available?"};
    KEY -->|No| WIZARD["Synchronize key via trusted OMEMO device or import recovery key"];
    WIZARD --> KEY;
    KEY -->|Yes| OMEMO["Prepare OMEMO, including device trust"];
    OMEMO --> PEP["Discover PEP and publish-options"];
    PEP --> NODES["Create or verify index, content, and Jingle-offer nodes"];
    NODES --> IDS["Request encrypted indexes"];
    IDS --> DECRYPT["Authenticate and decrypt indexes"];
    DECRYPT --> CACHE["Update note cache"];
    CACHE --> READY["Encrypted note storage ready"];
```

Incoming index publication events update or invalidate the cache. Reconnect,
purge, and node deletion trigger a full refresh rather than assuming that the
event stream is complete.

Connection failures are classified by the backend. Authentication, TLS,
configuration, and protocol failures stop automatic reconnect until the user
changes the configuration. Socket failures, timeouts, temporary stream errors,
and retryable stanza errors keep local/outbox state intact and retry after 30,
60, 120, 240, and then 300 seconds. On Qt 6.4 or newer, a system reachability
change to an available network triggers an immediate attempt instead of waiting
for the current delay to expire.

## Note synchronization

### Load and save

```mermaid
sequenceDiagram
    participant UI as AnyKeep
    participant O as Persistent outbox
    participant S as XmppStorage
    participant B as XmppBackend
    participant P as Private PEP nodes

    UI->>S: loadNoteAsync(noteId)
    S->>B: fetch index and content
    B->>P: request encrypted index item
    P-->>B: index envelope
    B->>P: request encrypted content item
    P-->>B: content envelope
    B->>B: decrypt and verify matching ID and revision
    B-->>S: loaded note
    S-->>UI: complete load job

    UI->>O: persist save intent and plaintext draft locally
    O->>S: saveNoteAsync(note)
    S->>B: save note with loaded revision
    B->>P: fetch current server revision
    alt server revision differs
        P-->>B: newer revision
        B-->>S: conflict and remote note
        S-->>O: invoke conflict resolver
        O->>O: preserve remote winner under original ID
        O->>S: publish losing local edit as a new note
        S-->>UI: notify about conflict copy
    else revision matches
        B->>B: generate revision and encrypt content/index
        B->>P: publish content item
        B->>P: publish index item
        B-->>S: saved note
        S-->>O: success, remove outbox record
        S-->>UI: noteAdded or noteModified
    end
```

Conflict detection is optimistic, not atomic compare-and-swap: XEP-0060 has no
`If-Match` equivalent. A narrow race remains between checking the server
revision and publishing. `parentRevision` and `originId` preserve enough
information to detect sibling revisions published from the same parent. When a
PEP event displaces a sibling revision authored by this installation, the same
resolver is invoked. Other installations converge on the server winner without
creating duplicate copies.

Conflict handling is policy-based through `ConflictResolver`. The default
`CopyConflictResolver` is lossless: it retains the visible remote version under
the original ID, gives the losing local draft a new ID, publishes it as
`<title> (conflict <local time>)`, and notifies the user. Alternative policies
can keep the durable draft for an interactive decision, explicitly discard it,
or later implement a merge UI.

Publishing content and index is also not a server-side transaction. Content is
published first and index second so readers never observe a new index pointing
at content that has not been uploaded. Because the content item for a note is
replaced in place, a failure after the content write but before the index write
can leave the old index pointing at a newer content revision. Readers treat
that pair as a transient inconsistent snapshot and never combine it.

The durable outbox is also the repair source for this state. XMPP opts into
draft-snapshot retry: if loading the remote body fails with a retryable
inconsistent snapshot, `DraftManager` reconstructs the save from its encrypted
draft and captured base revision. Both XMPP backends check concurrency against
the index alone before publishing, so the retry can safely write content and
index again without first requiring the broken pair to be readable. A real
index revision conflict still loads the complete remote note for the conflict
resolver and never overwrites it silently.

### Delete

Deletion is also durable. AnyKeep first writes a `Delete` record to the encrypted
outbox, then retracts the index, content, and this installation's attachment
offer items asynchronously. Successful or already-missing items complete the
operation. Retracting the index first makes the note disappear promptly;
removing offers last avoids making its media unavailable before the note itself
is gone. A temporary error retains the record and retries with a delay capped
at five minutes.

```mermaid
graph TD;
    REQUEST["User deletes note"] --> RECORD["Persist encrypted Delete operation"];
    RECORD --> INDEX["Retract index item"];
    INDEX --> CONTENT["Retract content item"];
    CONTENT --> OFFERS["Retract this installation's Jingle offers"];
    OFFERS --> SUCCESS["Success or item-not-found"];
    SUCCESS --> DONE["Remove outbox record"];
    INDEX --> TEMP1["Temporary index error"];
    CONTENT --> TEMP2["Temporary content error"];
    OFFERS --> TEMP3["Temporary offer error"];
    TEMP1 --> RETRY["Keep operation and retry with bounded backoff"];
    TEMP2 --> RETRY;
    TEMP3 --> RETRY;
    INDEX --> PERM1["Permanent index error"];
    CONTENT --> PERM2["Permanent content error"];
    OFFERS --> PERM3["Permanent offer error"];
    PERM1 --> HOLD["Keep operation for diagnosis"];
    PERM2 --> HOLD;
    PERM3 --> HOLD;
```

## Storage-key exchange between own devices

The storage master key and the OMEMO identity key are different things:

- the random storage master key encrypts AnyKeep index/content envelopes;
- OMEMO device identities authenticate installations and protect the IQ that
  transports the encoded storage recovery key;
- trust is limited to devices published by the same bare JID and still requires
  explicit user approval when it cannot be established safely.

The first plaintext `trust-request` contains no storage key. It bootstraps trust
by presenting the new device's public OMEMO identity. The actual key request and
response are sent only after trust approval and are OMEMO encrypted.

```mermaid
sequenceDiagram
    actor U as User
    participant N as New AnyKeep device
    participant P as Account PEP
    participant E as Existing AnyKeep device

    N->>P: request OMEMO device list and bundles
    P-->>N: device IDs, labels, identity keys, pre-keys
    N->>E: disco info
    E-->>N: advertises anykeep key-sync feature

    alt fingerprint or bundle missing
        N->>P: refresh bundle
        P-->>N: bundle still invalid or repaired bundle
        N-->>U: Fingerprint unavailable or Repair required
    else candidate available
        N->>E: plaintext trust-request with new public identity
        E->>P: verify identity belongs to another own published device
        alt sender is unknown or belongs to another account
            E-->>N: reject or no approval
            N-->>U: trust failed or timed out
        else sender is an own device
            E-->>U: approve device fingerprint
            alt user rejects
                E-->>N: no key exchange
                N-->>U: approval rejected or timed out
            else user approves
                E-->>N: trust-approved
                N->>N: trust fingerprints and reset stale sessions
                N->>E: OMEMO-encrypted storage-key request
                E->>E: validate bare JID and trusted sender key
                alt existing device has no valid storage key
                    E-->>N: reject request
                    N-->>U: key not received
                else valid key available
                    E-->>N: OMEMO-encrypted recovery-key response
                    N->>N: decode and validate candidate key
                    N->>P: audit encrypted note indexes
                    P-->>N: note envelopes and key IDs
                    N-->>U: choose canonical key if multiple keys exist
                    N->>P: fetch index and content for accessible notes
                    N->>N: authenticate and validate ID/revision binding
                    opt records use a different storage key
                        N->>P: re-encrypt and publish only old-key records
                    end
                    U->>N: Finish recovery
                    N->>N: save selected key and apply backend configuration
                    N-->>U: accepted only after successful installation
                end
            end
        end
    end
```

### Error handling during key exchange

```mermaid
flowchart TD
    FAIL[Exchange step failed] --> KIND{Failure class}
    KIND -->|device list or bundle invalid| REPAIR[Refresh or repair own OMEMO publication]
    KIND -->|stale or undecryptable OMEMO session| SESSION[Reset cached peer sessions while preserving fingerprints]
    KIND -->|unknown sender or different bare JID| REJECT[Reject without exposing the storage key]
    KIND -->|user did not approve| CANCEL[Keep local state unchanged]
    KIND -->|IQ timeout or peer offline| TIMEOUT[Show timeout and allow a new attempt]
    KIND -->|response malformed or wrong request ID| INVALID[Discard response]
    KIND -->|multiple storage key IDs| AUDIT[Audit notes and request canonical-key selection]
    KIND -->|some note keys unavailable| PARTIAL[Report inaccessible note IDs; do not overwrite them]
    REPAIR --> RETRY[Retry from device discovery]
    SESSION --> RETRY
```

An incomplete OMEMO bundle is never accepted as a fingerprint. Repair only
restores the local device's publication when the server bundle has an empty
identity key and a previously cached bundle proves the expected identity. A
non-empty mismatching identity is not overwritten automatically.

## Encryption and privacy boundary

AnyKeep uses AES-256-GCM application-level envelopes. Associated data binds an
envelope to its key domain, PubSub node, and item ID. The index
and content payloads additionally cross-check note ID and revision.

The server can still observe:

- the account and connected resources;
- PEP node names and item UUIDs;
- full resource JIDs of Jingle providers, ciphertext sizes and hashes, update
  timing, and deletion timing;
- OMEMO device IDs, labels, and public bundles.

It cannot derive note titles, bodies, tags, formats, revisions, or timestamps
from the encrypted AnyKeep payload without the storage master key.

Local drafts, pending deletions, Jingle serving capabilities, the storage key,
and OMEMO state are also protected at rest. The storage key and state-wrapping
key are kept in the platform keychain; encrypted draft/outbox, Jingle
capability, and OMEMO state files live in the AnyKeep data directory.

## Iris integration

`IrisXmppBackend` implements the same AnyKeep-facing contract as `XmppWorker`:
connection lifecycle and error classification, PEP discovery/configuration,
PubSub events and note CRUD, OMEMO device/trust maintenance, storage-key audit,
and encrypted key-sync IQs. Iris OMEMO and trust state use separate encrypted
state files so switching builds never asks one backend to deserialize the
other backend's session format.

AnyKeep consumes Iris only through its canonical `Iris::Iris` CMake target,
whether Iris comes from a system package or the pinned FetchContent fallback.
The Iris backend uses the QCA generation selected by AnyKeep; bundled Iris never
builds a second QCA copy. No private-notes wire format depends on how Iris is
provided.

The Iris backend uses `Jingle::PublicationManager` for XEP-0358 authority and
request queuing. `IrisJinglePublicationProvider` registers before connection,
restores encrypted local factories as unverified, and lets Iris activate them
only after targeted PubSub verification. Incoming `<start/>` requests that
arrive during synchronization remain queued. A retract, purge, confirmed
absence, or failed exact comparison disables serving and never triggers an
automatic republish. After downloading and verifying an attachment from
another installation, AnyKeep publishes its own independently addressable
offer for the same ciphertext.

## Current limitations

- the XMPP password is stored in the platform keychain (with Psi's `xmpp`
  service used as an import source); `QSettings` remains a compatibility
  fallback on systems where no usable keychain is available;
- the note cache is in memory; the durable outbox protects local edits and
  deletions, but a cold start still refreshes indexes from PEP;
- the default resolver creates a lossless conflict copy; there is no automatic
  merge UI or remote revision history;
- PubSub does not provide an atomic transaction across revision check, content
  publication, and index publication;
- backend selection is currently a build-time choice; one binary does not switch
  between QXmpp and Iris at runtime;
- direct Jingle media publication is currently implemented only by the Iris
  backend; the QXmpp backend still needs an equivalent publication provider;
- if an installation is offline for the entire lifetime of a note-deletion
  event, cleanup of that installation's now-orphaned offers requires an
  explicit authoritative reconciliation path; a possibly partial PubSub page
  is deliberately never treated as a deletion list;
- servers that reject item-ID discovery fall back to one page, which may be
  partial when the server does not expose a usable continuation API.

## Suggested validation matrix

1. New account: create nodes, save, restart, load, edit, and delete.
2. Two online resources: verify publish/retract events in both directions.
3. Conflict: load one revision on two devices and save both independently.
4. Offline save/delete: restart before reconnecting and verify outbox recovery.
5. Fresh device: clear one installation and complete trust plus key transfer.
6. Rejected trust: verify no encrypted storage key is sent.
7. Broken/missing own bundle: verify Repair restores only the expected identity.
8. Different storage keys: audit, choose canonical key, and re-encrypt notes.
9. Missing historical key: verify inaccessible notes are reported and preserved.
10. Server without item-ID discovery: verify partial-page warning behavior.
11. No HTTP Upload service: save and load media through Jingle only.
12. Restart a provider: send `<start/>` before and after targeted PubSub
    verification and confirm that the early request waits.
13. Retract an offer from another own device and verify that the local cache
    neither serves nor republishes it.
14. Download on a second installation, take the original provider offline, and
    verify that the second installation's offer can still serve the ciphertext.
