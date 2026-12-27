# Structured editor architecture

## Ownership boundaries

- `NoteEditorPaneImpl.qml`: composes toolbar, find bar, and document editor.
- `EditorToolbarImpl.qml` / `EditorActionControllerImpl.qml`: user commands and
  toolbar presentation. Commands remain shared between desktop and mobile.
- `NoteBlockEditorImpl.qml`: composition, visual editor infrastructure, and the
  stable forwarding API used by delegates, toolbar, backend, and tests.
- `controllers/EditorSelectionController.qml`: document selection,
  clipboard/history transactions, structured paste, cut, and deletion.
- `controllers/EditorFocusController.qml`: editor registry/addressing,
  focus/state restoration, viewport preservation, and text insertion targets.
- `controllers/EditorMediaNavigationController.qml`: image/audio/attachment
  selection and removal, plus the common model-row navigation for every block type.
- `components/NoteBlockTextArea.qml`: the common editable text surface, including source
  synchronization, formatting, spell checking, link interaction, and local
  pointer/keyboard handling.
- `EditorBlockDelegate.qml`: visual shell for one model row and the structural
  reorder handle. Its handle geometry (a full-block-height grip at y=0) is
  shared by desktop and touch; only visibility differs. Do not add a fixed
  touch-only height or viewport-relative offset: tall blocks must retain the
  same full-height handle as desktop. Touch and stylus reorder grips require
  the platform long-press gesture before taking over from vertical scrolling;
  mouse dragging remains immediate. Keep long-press text selection and short
  taps on task markers independent of the reorder gesture.
- `EditorBlockFactories.qml`: creates the reusable `Component` factories once
  per editor instance and supplies them to delegates. Do not create a full
  factory set per delegate.
- `blocks/`: one component per structural block type. A block component may
  call the public coordination API exposed by `editorView`, but must not own
  document-wide selection or history state.
- `InterBlockHitLayer.qml` / `TrailingDocumentArea.qml`: blank-boundary pointer
  handling.
- `support/EditorMarkdownRendering.js`: pure Markdown-to-QTextDocument rendering
  transformations.
- `EditorReorderController.qml`, `components/ListBlockEditor.qml`, and `components/TagLineEditor.qml`:
  editor adapters over the generic primitives in `../reorder/`.

## Invariants

- `NoteBlockModel` is canonical. QML delegates may mirror roles for editing or
  animation but commit one model mutation per user operation.
- Public methods used by toolbar, history, tests, or block components stay on
  `NoteBlockEditorImpl`; implementation files must not reach into another
  block delegate by private id.
- Media blocks use `anykeep-media:` references and the shared encrypted media
  store. Image, audio, and attachment delegates must not create a parallel
  persistence path.
- A focused text delegate may defer applying `sourceText`; history restoration
  must flush or apply that pending value before restoring cursor state.
- Structural `NoteBlockModel` edits publish row removals/insertions through
  `replaceBlocks()`, never a model reset: `ListView` regenerates a reset model
  from the top of the document, which makes the viewport jump.
- After a list's row count changes, complete its `Column` layout before
  transferring focus or querying caret geometry. A newly created Repeater row
  initially has `y = 0`; revealing it before positioning scrolls to the list's
  beginning even when all surviving delegates remain intact. Selection, swipe,
  and drag-out deletion use `focusAfterListItemsRemoved()` to target the surviving
  neighbour at the removed range. Swipe and drag-out removals pass the known
  range through the list's projection helper to preserve identical-item delegates.
- Never position the editor view (`positionViewAtIndex`, `contentY`) from code
  that runs while `ListView` creates a delegate (`Component.onCompleted`,
  `registerEditor`). Defer to the next event-loop turn; otherwise ListView
  discards every delegate and rebuilds the viewport from an estimated offset.
- Bring focus targets into view with `revealBlock()` / `revealEditorRange()`
  (smallest scroll), never `ListView.Contain`, and never restore an absolute
  `contentY` after undo/redo. When a target text editor is already instantiated,
  reveal its caret/selection rather than the enclosing list or table, even if
  the whole block fits in the viewport. Focus regained through window activation or a
  closing popup must not scroll to the caret. The view has no current row:
  keep `currentIndex: -1` and ListView key navigation disabled.
- Resolve focus only to editors belonging to the current
  `ListView.itemAtIndex(blockIndex)` delegate. Qt 6.4 can keep detached editors
  registered with their old index and `visible = true` until destruction;
  those stale registry entries must not complete a pending focus request.
- Root-level facade files remain intentionally tiny and preserve compatibility
  for desktop resource URLs and the mobile QML module.

## No post-glitch correction

For text, list, and document changes, update only the affected blocks/items
and retain all surviving editor delegates and their `QTextDocument` instances.
Do not compensate for needless delegate destruction by scheduling a later
scroll, focus, selection, or content rewrite. The existing event-loop deferrals
used for genuine asynchronous delegate creation are not permission to repair
an avoidable visual glitch after it has occurred. If the correct incremental
update is too invasive, defer the feature instead of adding such a workaround.

## `NoteBlockEditorImpl` public API owners

| API group | Implementation owner |
| --- | --- |
| `registerEditor`, addresses, capture/restore, `focus*`, speech target | `EditorFocusController.qml` |
| selection ranges, transactions, copy/cut/paste, structured delete | `EditorSelectionController.qml` |
| `select*Block`, `remove*Block`, adjacent/boundary navigation | `EditorMediaNavigationController.qml` |
| insert/convert/inline formatting, menus, block factories and layout | `NoteBlockEditorImpl.qml` |

Keep existing public properties as aliases and public methods as short
forwarders when implementation moves. Controllers receive the editor view,
model, and backend explicitly; they must not reach into private visual ids.

## Focused verification

```sh
cmake --build build/Desktop-Debug --target editor_tests -j4
ctest --test-dir build/Desktop-Debug -L editor --output-on-failure
```

## Visual media and playback ownership

- `blocks/MediaBlock.qml` is an editor adapter: block-model state, layout and
  alignment, selection, reorder, resize, and context-menu commands. Its single
  visual gesture layer handles both images and videos, without covering
  transport buttons. It should not paint its own video placeholder or layer
  a separate outline over video. Keep its context menu declaratively populated
  with visibility bindings and refresh platform/storage state in
  `refreshMediaContextMenu()` before opening; rebuilding menu items while the
  FluentWinUI3 popup is visible makes entries disappear during hover. On touch
  targets, image Copy/Convert/Reset and Remove Media live in the overflow menu;
  Copy is also a direct context-menu entry. The only separator in both media
  menus is the one before Remove Media. Image Copy is shown only when
  `MediaSyncService` reports the complete object available locally; never offer
  it for a partial remote cache.
- `blocks/MediaVideoCard.qml` is the **single** visual video card. Its outer
  `Rectangle` owns the background, corner radius and border. Within it a
  dedicated preview frame owns poster/placeholder/live video, and the transport
  controls occupy a separate bottom row **inside** the same card.
- `blocks/MediaTransportControls.qml` owns the controls for audio, inline video
  and detached video on desktop and Android. Audio adds a header and STT; video
  adds fullscreen/window controls. Keep playback, seeking and menu actions in
  this single component. Use `touchMode` for target sizes and spacing. Parent
  cards size the transport from its implicit height, including native style and
  font metrics; controls must not derive their sizes from the parent's height.
  Use lazy loaders so inactive media types cannot instantiate duplicate editors,
  playback buttons or media output instances.
- `blocks/MediaTitleField.qml` edits timed-media titles inline through the model
  and one editor history transaction. Audio titles live in the header row;
  video titles overlay the paused preview. The gesture area excludes that title.
- `blocks/MediaCornerMask.qml` restores the owning card's rounded corners above
  its rectangular poster/video/control children, using palette colors and small
  Canvas surfaces without requiring a GPU effect.
- `blocks/MediaPlayerWindow.qml` is an independent presentation of a borrowed
  playback session. Its engine and lease belong to the application, not a note.
- `blocks/MediaVideoSurface.qml` is the lazy decoder/video-output adapter,
  including fullscreen presentation; it must not own the card's inline border
  or the editor's media layout.
- Video descriptor dimensions determine **frame** aspect ratio. A verified
  poster may supply an unknown ratio; 16:9 is the final fallback. The transport
  row adds its own height without obscuring the frame or altering that ratio.
  Image-only blocks keep their original image-presentation behavior.

For video UI tests, verify ownership and relative geometry (preview and
transport are both children of a single card, with one outer border), not just
whether several independent rectangles happen to overlap. Video markup and
media synchronization state remain shared with other media types.

## Font-independent media controls

`blocks/MediaBlock.qml` uses bundled SVG icons from `core.qrc` through
`shared/ThemedIconImpl.qml` for full screen, the media overflow menu and
resetting media presentation. Do **not** replace these controls with Unicode
pseudo-icons (`⛶`, `⋮`, `↺`): Android system fonts can lack these glyphs and
display missing-character boxes. Explicit `__bundled__` fallbacks avoid
depending on a system icon theme. Palette-based tinting maintains contrast
for both light and dark themes. Keep the existing keyboard shortcuts, tooltips,
accessibility labels and actions unchanged.

The editor QML regression test verifies the vector files are embedded under
`:/svg/` and that the actual image-provider-backed control glyphs load. The
Android and desktop builds both need to retain the shared core resource pack.


## Media synchronization presentation

The editor exposes `NoteEditor.mediaSync`, backed by a provider-independent
per-editor `MediaSyncController`. Use `MediaSyncIndicator.qml` for visual and
audio blocks and the note toolbar. The mobile `MobileNoteTopBar` uses the
same component. Never infer offline media completion from playback position,
network bytes or individual range completion. The controller deduplicates
identical content and aggregates verified plaintext bytes without affecting
the document, manifest or undo history. Keep the four state glyphs,
rotation-only-while-transferring behavior, tooltips and accessible names.
Do not import plugin-specific QML types into editor blocks.

## Media interaction

Transport-background clicks focus/select the media block; title clicks enter
inline editing, and playback/menu/slider controls retain their own actions.
Outside title editing, Up/Down visit the immediately adjacent model block,
including images, audio and attachments; Left/Right adjust supported visual
alignment. All inter-block transitions use `navigateBlock()` and `focusBlock()`;
never find the next block by scanning the registry of text editors. Lists and
tables retain their own movement within the block and leave it only at a visual
line boundary. Block focus selects the first/last field and waits for unloaded
delegates instead of falling back to a different row. Boundary field indexes
come from model item/cell counts, not the set of already registered editors.
Exiting a terminal structural block uses the existing temporary paragraph
insertion/cleanup path.
Fullscreen owns Escape until it returns to the source window; only
then may the note's close shortcut handle another Escape. Build media context
menus from current capabilities when opening, inserting separators only between
nonempty action groups. Filesystem ownership actions use the platform backend
and the shared LocalMediaStore; they never rewrite document media URLs.
