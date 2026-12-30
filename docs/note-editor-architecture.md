# Note editor architecture

## Goal

Desktop and Android use one editing controller, one structured document model,
one history implementation, one transfer/formatting contract, and one adaptive
QML toolbar. Platform shells provide only window chrome and operating-system
integrations. They do not implement checkpoint, close, recovery, publication,
or draft lease rules.

## Current structure

`NoteEditor` is the canonical shared live model/controller. `DraftManager`
returns it through `acquireEditor()`, so manager, standalone and other shells
showing the same logical note bind to the same object. It owns canonical text,
format/media state, one `NoteBlockModel`, the stable draft UUID and the
document-wide undo/redo history. See [Live note model](note-live-model.md) for
identity and lifetime rules.

```mermaid
flowchart TD
    DM[DraftManager]
    DS[Encrypted DraftStore]
    NE[NoteEditor]
    BM[NoteBlockModel]
    DH[NoteDocumentHistory]
    TB[EditorToolbar.qml]
    QB[NoteBlockEditor.qml]

    subgraph DesktopStandalone[Desktop standalone shell]
        NW[NoteDialog / QQuickView]
        DHOST[StandaloneNoteWindow.qml]
        DPB[DesktopEditorPlatformBackend]
    end

    subgraph DesktopManager[Desktop manager]
        MW[NotesManagerWindow]
        WC[NotesWorkspaceController]
        MP[NotesManagerPage.qml]
    end

    subgraph Android[Android shell]
        MA[MobileApplication]
        AP[NotesPage / NoteEditorPage]
    end

    NE --> DM
    DM --> DS
    NE --> BM
    NE --> DH
    QB --> BM
    QB -->|editorBackend| NE
    TB -->|commands| NE
    TB --> QB

    NW --> NE
    NW --> DHOST
    DHOST --> QB
    DHOST --> DPB
    QB -. platformBackend .-> DPB

    MW --> WC
    WC --> NE
    MW --> MP
    MP --> TB
    MP --> QB
    MP -. desktop platformBackend .-> DPB

    MA --> WC
    AP --> TB
    AP --> QB
```

`NoteBlockEditor.qml` uses `NoteEditor` as its `editorBackend` on both
platforms. This API contains history, structured clipboard, formatting, links,
Markdown serialization, and media-manifest operations.

`DesktopEditorPlatformBackend` contains the optional desktop-only services:
spell checking, native image drag, file dialogs, image import, and Save As.
Android passes `null` as `platformBackend` and uses Android-specific application
services for Share, Export, launcher shortcuts, and opt-in speech recognition.

## Structured list editing

`Ctrl+Shift+7/8/9` selects numbered, bullet, and task lists using the physical
number row. `NoteEditor` filters key events on the Quick windows of its
registered document views, including the window of the Qt Quick fixture.
Only the focused document view handles the command. Native key codes identify
the key independently of layout and Shift-produced punctuation; digit key
values are a fallback for events without native information. `ShortcutOverride`
reserves the combination and `KeyPress` invokes the view's `insertListBlock()`
once, through the same document transaction as the toolbar.

List conversion captures model-addressed selection ranges and direction before
a toolbar popup takes focus. The captured range contains values, not editor
delegate pointers, so it survives native selection loss and view virtualization.
Toolbar, keyboard and programmatic commands share the same conversion path and
history transaction. A changed document invalidates the captured range; the
command must then stop rather than insert at a fallback caret. Plain-text
conversion uses the shared literal-to-Markdown transfer contract.

Lists keep one canonical representation in `NoteBlockModel`. The QML list
component mirrors model roles only for delegate creation; a drag preview does
not incrementally mutate either model. On release, one `moveListSubtree()`
operation transfers the item and its descendants, preserves marker kinds and
task state, and adjusts relative indentation.

Item insertion and removal retain the surviving row editors and their text
documents. The list `Column` completes positioning after its row count changes,
before a command hands focus to a new editor. This makes caret visibility use
the row's actual coordinates instead of its initial position at the top of the
list. Deleting selected items, swiping, and dragging out of the viewport share
`focusAfterListItemsRemoved()`: focus the surviving sibling at the removed
range, or the final remaining item when deleting the tail. Swipe and drag-out
removals pass the exact range through the list's projection helper so identical text
does not cause the wrong delegate to be discarded. Removing every item enters
the paragraph that replaces the list. Focus and history restoration
reveal the target editor's caret or selection. The enclosing block is located
only when that editor still needs to be instantiated; showing a complete list
that fits in the viewport must not displace a user editing its lower items.

Focus resolution accepts only editors belonging to the current
`ListView.itemAtIndex(blockIndex)` delegate. In Qt 6.4, an evicted editor can
remain registered with its previous index and `visible = true` until its
destruction handler runs. Such detached editors must not satisfy a focus
request; reveal the requested model row and wait for its live editor.

```mermaid
flowchart LR
    H[reorder/ReorderDragHandle.qml] -->|absolute dx/dy| RC[EditorReorderController.qml]
    RL[reorder/LinearReorderLayout.qml] -->|normalized boundaries| RC
    LB1[ListBlockEditor.qml source] -->|register rows and boundaries| RC
    LB2[ListBlockEditor.qml target] -->|register rows and boundaries| RC
    RC -->|collapse source / open target gap| LB1
    RC -->|drop indicator and indent| LB2
    RC -->|one operation on release| BM[NoteBlockModel::moveListSubtree]
    BM --> HIST[NoteDocumentHistory]
    BM --> LB1
    BM --> LB2
```

`EditorReorderController.qml` is document-scoped, so hit testing includes every
instantiated list block. The shared reorder layout normalizes vertical
insertion boundaries separately from animated gaps, while horizontal pointer
position chooses a structurally valid indent. Dragged rows use absolute pointer
translation plus layout compensation, preventing drift while neighboring rows
animate into the vacated space.

`ListBlockEditor.qml` owns marker geometry and vertical item spacing. Bullet,
task, and numbered markers share one fixed-width slot and align with the first
text line. Markdown continuation lines are normalized by `NoteBlockModel` to
the CommonMark content column, including six spaces after a task marker.

Both the standalone note window (`NoteDialog`) and the desktop note manager
are pure Qt Quick top-level windows connected to the same controller, model,
toolbar, and block editor. The retired `NoteWidget` shell is no longer built.
`DesktopNoteEditorHost` remains only as a test fixture for existing embedded
QML tests; it is not part of the application library.

## Block boundary navigation

All block types cross document boundaries through `navigateBlock()` on
`NoteBlockEditorImpl`, implemented by `EditorMediaNavigationController`.
The target is the adjacent `NoteBlockModel` row; the registry of instantiated
text editors is never used to skip media or unloaded blocks. Text, list and
table delegates handle movement within their own fields and call this common
path only at the first or last visual line.

`EditorFocusController.focusBlock()` dispatches that row to media selection,
tag editing, or the first/last text field of a text-bearing block. A block
boundary request waits for the requested delegate to exist; it cannot use the
history-restoration fallback to an unrelated resident editor. Up enters the
last list item/table cell, while Down enters the first.
Subfield indexes come from the model's item/cell counts, so a newly added
boundary field cannot be replaced by the last editor that has already registered.

Leaving a terminal structural block uses `insertParagraphAtBoundary()` to
create a temporary typing position. The ordinary empty-paragraph cleanup
discards it on blur; entering text makes it regular document content. Keyboard
navigation must not append a separate permanent empty paragraph. Ordinary
text at the end of a note does not create another block on Down.

## Lifecycle ownership

Only the shared `NoteEditor` performs editing lifecycle transitions; individual
shells hold view leases rather than independent editor sessions:

```mermaid
stateDiagram-v2
    [*] --> Open: acquireEditor / view lease
    Open --> Dirty: model contents changed
    Dirty --> Editing: save checkpoint
    Editing --> Dirty: model contents changed
    Open --> Closed: close without changes
    Editing --> Ready: last view closes
    Ready --> Publishing: DraftManager
    Publishing --> [*]: storage accepts note or proves no-op
    Publishing --> Retry: retryable or paused failure
    Retry --> Publishing
```

Shells must flush their active QML delegate before asking `NoteEditor` to save or
close. Android additionally commits the input method's preedit text. Losing
focus checkpoints but does not mark a draft Ready. Closing a standalone window,
leaving an Android editor, switching the manager preview, or closing the manager
calls the same `NoteEditor::close()` protocol.

Standalone Quick windows share a QML engine. Logical close removes a window
from the open-window registry immediately, while its QML tree survives until
`deleteLater()` is delivered. During application shutdown, `Main` closes the
windows and then calls `NoteDialog::shutdownQmlEngine()`: deferred deletion of
these views must finish before garbage collection and engine destruction.
Otherwise live controls can evaluate bindings after Fluent style singletons
have already been destroyed. Keep this teardown before the event loop stops
so Qt Quick image-loading infrastructure can also shut down cleanly.

All views of one logical note share the same model, so in-process focus changes
do not synchronize independent document snapshots. `reloadNewerDraft()` remains
a recovery/compatibility path for a clean live model when a newer durable
checkpoint exists outside the current model lifetime.

## Shared notes manager

The manager uses the existing data path rather than a second mobile model:

```mermaid
flowchart LR
    NM[NoteManager / NoteStorage] --> LM[NotesModel]
    LM --> SM[NotesSearchModel]
    SM --> WC[NotesWorkspaceController]
    WC --> PAGE[NotesManagerPage.qml]
    WC --> NE[Current NoteEditor]
```

`NotesModel` exposes storage and note roles to QML, asynchronous per-storage
refresh, loading/error state, in-memory pagination, and drag metadata.
`NotesSearchModel` performs title/tag filtering and optional asynchronous body
search. `NotesWorkspaceController` is deliberately thin: it owns selection,
load jobs, create/delete/move commands, and the current `NoteEditor`, while all
draft semantics remain in `NoteEditor` and `DraftManager`.

`NotesManagerPage.qml` is adaptive. Desktop embeds the current editor beside the
notes tree. Android uses the same list/controller but opens the current editor
on its existing navigation page.

## Platform responsibilities

| Responsibility | Shared core/QML | Desktop-only | Android-only |
| --- | --- | --- | --- |
| Draft checkpoint, leases, close and publication transition | `NoteEditor` / `DraftManager` | No | No |
| Canonical document model and history | `NoteEditor` / `NoteBlockModel` | No | No |
| Clipboard, formatting, links and Markdown serialization | `NoteEditor` / shared QML | No | No |
| Editor toolbar | `EditorToolbar.qml` | Host | Host |
| Notes list/search/workspace | Shared model/controller/QML | Pure Quick window | Mobile navigation shell |
| Spell checking, native image drag and file dialogs | No | `DesktopEditorPlatformBackend` | No |
| Find in the structured document | `NoteBlockModel` / `NoteFindBar.qml` | Host shortcut | Overflow menu |
| Async confirmation/information requests | `DialogService` / `DialogHost.qml` | Host integration pending | Mobile shell |
| Export and Share | Shared note contents | Native file/print services | Android Share/document intents |
| Pinning | Shared note identity | Desktop-note plugin and always-on-top flag | Pinned launcher shortcut |
| Speech input | Provider contract | Desktop provider plugins | Opt-in Android service fallback |
| Window geometry and standalone chrome | No | `NoteDialog` / `StandaloneNoteWindow.qml` | No |
| IME/background/system Back handling | No | No | Mobile shell |

## Current migration status

The hidden `NoteEdit : QTextEdit` compatibility editor and `TypeAheadFindBar`
have been removed. Find is implemented directly by `NoteBlockModel` and the
shared QML editor. Print and export construct a temporary `QTextDocument` when a
renderable desktop document is required; they do not depend on a hidden editor.
There is no user Save command: `NoteEditor` checkpoints drafts automatically,
while Export and Share are explicit external-output actions.

`NoteDialog` is now a pure Quick standalone host, with desktop
print/export, speech input, sticky-note pinning, always-on-top state and window
geometry adapted around `StandaloneNoteWindow.qml`. The unused widget editor
has been removed from production.

## Desktop presentation

Desktop file and directory pickers use Qt Quick Dialogs. Confirmation and error
prompts use the same Qt Quick stack. The desktop PrintService uses the XDG
Print portal on Linux, PDFKit and AppKit on macOS, and PrintDlgEx with GDI on
Windows (one rasterized page at a time). PDF rendering is provided by Qt Gui;
opening or saving a PDF is the fallback when the platform print API is absent.
Cancellation never triggers the fallback.

The native tray adapters live in the integration plugins rather than
`libanykeep`. BaseIntegration owns StatusNotifierItem and DBusMenu with an XCB
XEmbed fallback on Linux and Shell_NotifyIcon on Windows. The macOS integration
owns NSStatusItem; BaseIntegration compiles the same adapter for its macOS
fallback. A private shared wrapper in `plugins/commontray` is compiled directly
into each consuming plugin. The searchable tray popup uses Qt Quick. The
desktop shell does not use QPA or Qt Gui private headers. Widgets,
QuickWidgets and PrintSupport are no longer required by the application,
packages or tests.

## Remaining migration

Complete Android IME, shortcut, process-death, rotation, physical-device and
release-build hardening.

Each migration step must move the existing implementation and immediately make
both platforms use it. A parallel mobile editor or lifecycle implementation is
not an acceptable intermediate endpoint.
