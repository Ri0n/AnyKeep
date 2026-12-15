import QtQuick
import "../components" as Editor

Editor.NoteBlockTextArea {
    id: textCell
    required property var block
    titleDocument: block.index === 0
    blockIndex: block.index
    width: block.width
    discardEmptyBlockOnFocusLoss: true
    sourceText: editorView.blockModel && editorView.blockModel.markdown
                ? editorView.markdownForRendering(block.blockText) : block.blockText
    keyHandler: function(event) {
        const inputModifiers = event.modifiers
                & (Qt.ShiftModifier | Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)
        if (event.text === "`" && !(inputModifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))) {
            const range = codeFenceRange(cursorPosition, 2)
            if (range && editorView.replaceTypedCodeFence(textCell, range.start, range.end, false))
                return true
        }
        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                && !inputModifiers && selectionStart === selectionEnd
                && tagLineCandidate(true)) {
            // Complete the structural conversion before TextArea can insert a
            // newline. Enter finishes the tag line and continues in the next
            // ordinary text block; Shift+Enter keeps its normal line-break
            // behavior.
            return tryPromoteTagLine(true, true)
        }
        // Keys.BeforeItem runs before TextArea inserts the space.  Arm
        // a zero-delay retry while the unspaced token is still intact;
        // the timer then sees the final "#tag " document after the
        // built-in key handler has completed.
        if (event.key === Qt.Key_Space
                && !(event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))
                && selectionStart === selectionEnd && tagLineCandidate(true))
            scheduleTagLinePromotion(false)
        return editorView.handleHeadingShortcut(event, textCell)
    }
    property bool deferredTagLineForce: false
    property bool titleImeSplitQueued: false
    property bool codeFenceImeQueued: false
    finalizeInputMethodEdit: function() { return scheduleTitleImeSplit() || scheduleCodeFenceIme() }

    // A fence is a whole empty body line, not an inline code span, a title
    // or a literal inside a structural code editor.
    function codeFenceRange(end, count, checkSelection = true) {
        if (!activeFocus || titleDocument || readOnly || syncingSourceText || inputMethodComposing
                || !editorView.blockModel || !editorView.blockModel.markdown
                || (checkSelection && selectionStart !== selectionEnd) || end < count
                || editorView.selectionSpansEditors || editorView.wholeDocumentSelected)
            return null
        const plain = normalizedTagLinePlainText()
        const start = plain.lastIndexOf("\n", end - 1) + 1
        if (end > plain.length || end - start !== count
                || plain.substring(start, end) !== "`".repeat(count)
                || (end < plain.length && plain.charAt(end) !== "\n"))
            return null
        return { start: start, end: end }
    }

    // A soft keyboard can commit one or all three characters without a key
    // event. Only recognize a new insertion, never loaded or restored text.
    function scheduleCodeFenceIme() {
        if (!androidImeWorkaround || !observedPlainTextInitialized || inputMethodComposing)
            return false
        const previous = observedPlainText
        const current = currentPlainText()
        const added = current.length - previous.length
        if (added < 1 || added > 3)
            return false
        let position = 0
        while (position < previous.length && current.charAt(position) === previous.charAt(position))
            ++position
        if (current.substring(position, position + added) !== "`".repeat(added)
                || current.substring(position + added) !== previous.substring(position))
            return false
        // During textChanged Qt may not have updated its cursor/selection yet.
        const range = codeFenceRange(position + added, 3, false)
        if (!range)
            return false
        if (codeFenceImeQueued)
            return true
        codeFenceImeQueued = true
        // Leave the input-method event before replacing its QTextDocument.
        // Do not commit the transient fence to the model in the meantime.
        Qt.callLater(function() {
            if (!textCell)
                return
            textCell.codeFenceImeQueued = false
            if (textCell.currentPlainText() !== current || textCell.observedPlainText !== previous)
                return
            if (textCell.cursorPosition === range.end && textCell.codeFenceRange(range.end, 3)
                    && editorView.replaceTypedCodeFence(textCell, range.start, range.end, true))
                return
            textCell.commitChangedText(textCell.activeFocus)
        })
        return true
    }

    // Soft keyboards can commit Return via QInputMethodEvent without sending
    // Qt.Key_Return. If the title keeps that newline, the title TextArea and
    // the new body block can both render the body text. Split it exactly once,
    // outside the IME's synchronous textChanged delivery.
    function scheduleTitleImeSplit() {
        if (!androidImeWorkaround || !titleDocument || !activeFocus
                || syncingSourceText || inputMethodComposing
                || !editorView.blockModel || editorView.blockModel.blockTypeAt(0) !== 0)
            return false
        const plain = normalizedTagLinePlainText()
        const separator = plain.indexOf("\n")
        if (separator < 0)
            return false
        if (titleImeSplitQueued)
            return true
        const before = markdownRange(0, separator)
        const after = markdownRange(separator + 1, length)
        const caret = Math.max(0, cursorPosition - separator - 1)
        titleImeSplitQueued = true
        Qt.callLater(function() {
            titleImeSplitQueued = false
            if (!textCell.activeFocus || !editorView.blockModel
                    || editorView.blockModel.blockTypeAt(0) !== 0)
                return
            // Do not flush the title's transient multiline document before
            // splitting: setBlockText(0, ...) already splits it into the model,
            // so a second split would duplicate the body text.
            editorView.runEditTransaction("split-title-ime", function() {
                editorView.prepareForStructuralMutation(textCell)
                if (!editorView.blockModel.splitTitleBlock(before, after))
                    return false
                editorView.focusBlock(1, false, caret)
                return true
            }, false)
        })
        return true
    }

    function normalizedTagLinePlainText() {
        // QML TextEdit may expose QTextDocument paragraph/line
        // separators instead of an ASCII newline.  Normalize them
        // one-for-one so C++ line parsing and cursor offsets agree.
        return currentPlainText().replace(/\r\n/g, "\n")
                                 .replace(/[\r\u2028\u2029]/g, "\n")
    }

    function completionToken() {
        if (!activeFocus || syncingSourceText || inputMethodComposing || !editorView.blockModel
                || !editorView.blockModel.markdown || block.index !== 1
                || editorView.blockModel.blockTypeAt(0) !== 0 || selectionStart !== selectionEnd)
            return ""
        const firstLine = normalizedTagLinePlainText().split("\n")[0]
        return cursorPosition === firstLine.length ? firstLine : ""
    }

    function updateTagCompletion() {
        editorView.updateTagCompletion(textCell, completionToken(), [], function(name) {
            const token = completionToken()
            if (!/^[#*][^\s#*]*$/.test(token))
                return
            editorView.runEditTransaction("complete-tag", function() {
                const end = editorView.editorBackend.insertPlainText(textDocument, 0, token.length, "#" + name)
                if (end < 0)
                    return false
                cursorPosition = end
                return tryPromoteTagLine(true, false)
            }, false)
        })
    }

    onCursorPositionChanged: updateTagCompletion()

    function tagLineCandidate(force) {
        if (!activeFocus || syncingSourceText || (androidImeWorkaround && inputMethodComposing)
                || !editorView.blockModel || !editorView.blockModel.markdown
                || editorView.blockModel.blockTypeAt(0) !== 0
                || (block.index !== 0 && block.index !== 1))
            return null
        const plainText = normalizedTagLinePlainText()
        let bodyText = plainText
        if (block.index === 0) {
            // The visual second paragraph is the first body line.  A
            // Markdown writer serializes the same boundary as a blank
            // source line.  Some Qt versions also expose that separator
            // in the plain projection, so tolerate empty lines here.
            const titleEnd = plainText.indexOf("\n")
            if (titleEnd < 0)
                return null
            bodyText = plainText.substring(titleEnd + 1)
        }
        const bodyLines = bodyText.split("\n")
        let candidate = ""
        for (const line of bodyLines) {
            if (line.trim().length > 0) {
                candidate = line
                break
            }
        }
        if (candidate.length === 0 || candidate.trim().charAt(0) !== "#"
                || (!force && !/\s$/.test(candidate)))
            return null
        return { plainText: plainText, candidate: candidate }
    }

    function scheduleTagLinePromotion(force) {
        deferredTagLineForce = deferredTagLineForce || Boolean(force)
        tagLinePromotionTimer.restart()
    }

    function tryPromoteTagLine(force, focusFollowing) {
        const probe = tagLineCandidate(force)
        if (!probe)
            return false
        const markdownText = editorView.editorBackend.markdownText(textDocument)
        const position = cursorPosition
        let result = null
        editorView.runEditTransaction("promote-tag-line", function() {
            result = editorView.blockModel.promoteTagLineFromText(
                        block.index, probe.plainText, markdownText, position, Boolean(force))
            return Boolean(result && result.handled)
        }, false)
        if (!result || !result.handled)
            return false

        tagLinePromotionTimer.stop()
        deferredTagLineForce = false
        editorView.activeEditor = null
        if (focusFollowing) {
            editorView.activeTagLineIndex = -1
            Qt.callLater(function() {
                editorView.focusFollowingBlock(Number(result.tagRow), true)
            })
        } else if (result.focusTagLine) {
            editorView.activeTagLineIndex = Number(result.tagRow)
            Qt.callLater(function() {
                editorView.focusTagLineBlock(Number(result.tagRow), true, true)
            })
        } else {
            editorView.activeTagLineIndex = -1
            Qt.callLater(function() {
                editorView.focusBlock(Number(result.focusRow), false,
                                Number(result.cursorPosition))
            })
        }
        return true
    }

    Timer {
        id: tagLinePromotionTimer
        interval: 0
        repeat: false
        onTriggered: {
            const force = textCell.deferredTagLineForce
            textCell.deferredTagLineForce = false
            if (!textCell.tryPromoteTagLine(force))
                textCell.commitChangedText(textCell.activeFocus)
        }
    }
    commitText: function() {
        const value = editorView.blockModel && editorView.blockModel.markdown
            ? editorView.editorBackend.markdownText(textDocument) : text
        editorView.blockModel.setBlockText(block.index, value)
    }
    textFormat: editorView.blockModel && editorView.blockModel.markdown ? TextEdit.MarkdownText : TextEdit.PlainText
    onTextChanged: {
        // QTextDocument may still be normalizing the just-inserted
        // character while TextArea emits textChanged.  Replacing the
        // delegate/model synchronously from that signal can therefore
        // observe the pre-space document and miss "#tag ".  Defer only
        // plausible tag-line candidates to the next event-loop turn;
        // ordinary text keeps its existing immediate commit path.
        if (androidImeWorkaround && (scheduleTitleImeSplit() || scheduleCodeFenceIme()))
            return
        if (tagLineCandidate(false))
            scheduleTagLinePromotion(false)
        else
            commitChangedText(activeFocus)
        updateTagCompletion()
    }
    onLinkActivated: link => Qt.openUrlExternally(link)
}
