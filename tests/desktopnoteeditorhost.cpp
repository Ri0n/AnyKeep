#include "desktopnoteeditorhost.h"

#include "desktopeditorplatformbackend.h"
#include "editorcursorcontroller.h"
#include "localmediaimageprovider.h"
#include "noteblockmodel.h"
#include "noteeditor.h"
#include "textdroputils.h"
#include "themediconimageprovider.h"

#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMimeData>
#include <QPalette>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>

namespace AnyKeep {
namespace {
    bool invokeQmlBoolean(QObject *object, const char *method)
    {
        if (!object)
            return false;
        QVariant result;
        return QMetaObject::invokeMethod(object, method, Q_RETURN_ARG(QVariant, result)) && result.toBool();
    }

    QVariantMap captureQmlEditorState(QObject *object)
    {
        if (!object)
            return {};
        QVariant result;
        if (!QMetaObject::invokeMethod(object, "captureEditorState", Q_RETURN_ARG(QVariant, result)))
            return {};
        return result.toMap();
    }

    bool invokeQmlTextDrop(QObject *object, const QString &text, const QPointF &position,
                           const TextDropUtils::CodeDetection &code)
    {
        if (!object || text.isEmpty())
            return false;
        QVariant inserted;
        return QMetaObject::invokeMethod(object, "insertDroppedTextAtPoint", Q_RETURN_ARG(QVariant, inserted),
                                         Q_ARG(QVariant, text), Q_ARG(QVariant, position.x()),
                                         Q_ARG(QVariant, position.y()), Q_ARG(QVariant, code.language),
                                         Q_ARG(QVariant, code.isCode))
            && inserted.toBool();
    }

}

DesktopNoteEditorHost::DesktopNoteEditorHost(NoteEditor *editor, QWindow *parent) :
    QQuickView(parent), editor_(editor)
{
    Q_ASSERT(editor_);
    platformBackend_ = new DesktopEditorPlatformBackend(editor_, this);
    if (qGuiApp)
        qGuiApp->installEventFilter(this);
    platformBackend_->setDialogParent(this);
    platformBackend_->setDragSource(this);
    setResizeMode(QQuickView::SizeRootObjectToView);
    updateClearColor();
    installLocalMediaImageProvider(engine());
    installThemedIconImageProvider(engine());
    installEditorCursorController(rootContext());
    rootContext()->setContextProperty(QStringLiteral("noteBlockModel"), editor_->model());
    rootContext()->setContextProperty(QStringLiteral("noteEditor"), editor_);
    rootContext()->setContextProperty(QStringLiteral("desktopEditorPlatform"), platformBackend_);
    setSource(QUrl(QStringLiteral("qrc:/qml/DesktopNoteEditor.qml")));
}

DesktopNoteEditorHost::~DesktopNoteEditorHost()
{
    setSource(QUrl());
}

void DesktopNoteEditorHost::updateClearColor()
{
    setColor(QGuiApplication::palette().color(QPalette::Base));
}

NoteEditor     *DesktopNoteEditorHost::editor() const { return editor_.data(); }
NoteBlockModel *DesktopNoteEditorHost::model() const { return editor_ ? editor_->model() : nullptr; }

void DesktopNoteEditorHost::flushPendingEditorChanges()
{
    if (rootObject())
        QMetaObject::invokeMethod(rootObject(), "flushPendingEditorChanges");
}

void DesktopNoteEditorHost::insertText(const QString &text)
{
    QVariant inserted;
    if (rootObject()
        && QMetaObject::invokeMethod(rootObject(), "insertTextAtCursor", Q_RETURN_ARG(QVariant, inserted),
                                     Q_ARG(QVariant, text))
        && inserted.toBool()) {
        return;
    }
    if (model())
        model()->appendText(text);
}

void DesktopNoteEditorHost::focusEditor()
{
    requestActivate();
    if (rootObject())
        QMetaObject::invokeMethod(rootObject(), "focusInitialEditor");
}

void DesktopNoteEditorHost::insertTable()
{
    if (rootObject())
        QMetaObject::invokeMethod(rootObject(), "insertTableBlock");
}

void DesktopNoteEditorHost::insertList(int type)
{
    if (rootObject())
        QMetaObject::invokeMethod(rootObject(), "insertListBlock", Q_ARG(QVariant, type));
}

void DesktopNoteEditorHost::setWindowHovered(bool hovered)
{
    if (rootObject())
        rootObject()->setProperty("windowHovered", hovered);
}

int DesktopNoteEditorHost::insertionRowAt(const QPointF &position) const
{
    if (!rootObject() || !model())
        return model() ? model()->rowCount() : 0;
    QVariant result;
    if (!QMetaObject::invokeMethod(rootObject(), "insertionRowAtPoint", Q_RETURN_ARG(QVariant, result),
                                   Q_ARG(QVariant, position.x()), Q_ARG(QVariant, position.y()))) {
        return model()->rowCount();
    }
    return qBound(0, result.toInt(), model()->rowCount());
}

bool DesktopNoteEditorHost::canAcceptImageDrop(const QMimeData *mimeData) const
{
    return platformBackend_ && platformBackend_->canAcceptImageMimeData(mimeData);
}

bool DesktopNoteEditorHost::handleImageDrop(const QMimeData *mimeData, int row)
{
    return platformBackend_ && platformBackend_->insertImageMimeData(mimeData, row);
}

bool DesktopNoteEditorHost::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == qGuiApp && event->type() == QEvent::ApplicationPaletteChange)
        updateClearColor();
    return QQuickView::eventFilter(watched, event);
}

bool DesktopNoteEditorHost::event(QEvent *event)
{
    if (event->type() == QEvent::Enter)
        setWindowHovered(true);
    else if (event->type() == QEvent::Leave || event->type() == QEvent::Hide)
        setWindowHovered(false);

    if (event->type() == QEvent::WindowDeactivate) {
        flushPendingEditorChanges();
        if (focusReported_) {
            focusReported_ = false;
            emit focusLost();
        }
    } else if (event->type() == QEvent::WindowActivate && !focusReported_) {
        focusReported_ = true;
        emit focusReceived();
    }

    if (event->type() == QEvent::DragEnter) {
        auto *dragEvent    = static_cast<QDragEnterEvent *>(event);
        fileDragAccepted_  = platformBackend_->canAcceptFileMimeData(dragEvent->mimeData());
        imageDragAccepted_ = !fileDragAccepted_ && canAcceptImageDrop(dragEvent->mimeData());
        textDragAccepted_  = !fileDragAccepted_ && !imageDragAccepted_
            && !TextDropUtils::plainText(dragEvent->mimeData()).isEmpty();
        if (fileDragAccepted_ || imageDragAccepted_ || textDragAccepted_) {
            dragEvent->setDropAction(Qt::CopyAction);
            dragEvent->accept();
            return true;
        }
    } else if (event->type() == QEvent::DragMove
               && (fileDragAccepted_ || imageDragAccepted_ || textDragAccepted_)) {
        auto *dragEvent = static_cast<QDragMoveEvent *>(event);
        dragEvent->setDropAction(Qt::CopyAction);
        dragEvent->accept();
        return true;
    } else if (event->type() == QEvent::DragLeave) {
        fileDragAccepted_  = false;
        imageDragAccepted_ = false;
        textDragAccepted_  = false;
    } else if (event->type() == QEvent::Drop && (fileDragAccepted_ || imageDragAccepted_ || textDragAccepted_)) {
        auto         *dropEvent = static_cast<QDropEvent *>(event);
        const QPointF position  = dropEvent->position();
        const bool    fileDrop  = fileDragAccepted_;
        const bool    imageDrop = imageDragAccepted_;
        fileDragAccepted_       = false;
        imageDragAccepted_      = false;
        textDragAccepted_       = false;
        if (fileDrop || imageDrop)
            flushPendingEditorChanges();
        const bool handled = fileDrop
            ? platformBackend_->insertFileMimeData(dropEvent->mimeData(), insertionRowAt(position))
            : imageDrop ? handleImageDrop(dropEvent->mimeData(), insertionRowAt(position))
                        : invokeQmlTextDrop(rootObject(), TextDropUtils::plainText(dropEvent->mimeData()),
                                            position, TextDropUtils::detectCode(dropEvent->mimeData()));
        if (handled) {
            dropEvent->setDropAction(Qt::CopyAction);
            dropEvent->accept();
        } else {
            dropEvent->ignore();
        }
        return true;
    } else if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
        auto    *keyEvent = static_cast<QKeyEvent *>(event);
        QObject *root     = rootObject();

        // ShortcutOverride is only an opportunity to reserve shortcuts
        // before QML sees the corresponding KeyPress. Never run normal
        // editor/history key handling for it: doing so can synchronize the
        // active document before the actual text key event is delivered.
        if (keyEvent->matches(QKeySequence::SelectAll)) {
            if (event->type() == QEvent::ShortcutOverride) {
                keyEvent->accept();
                return true;
            }
            if (root && invokeQmlBoolean(root, "selectAllDocument"))
                return true;
        }

        if (event->type() == QEvent::ShortcutOverride)
            return QQuickView::event(event);

        if (invokeQmlBoolean(root, "documentHistoryOwnsFocus")) {
            const auto modifiers = keyEvent->modifiers();
            const bool plainText = !keyEvent->text().isEmpty()
                && !(modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier));
            const bool deletion = keyEvent->key() == Qt::Key_Backspace || keyEvent->key() == Qt::Key_Delete;
            editor_->updateHistoryViewState(captureQmlEditorState(root), !(plainText || deletion));
            if (keyEvent->matches(QKeySequence::Undo) && editor_->undo())
                return true;
            if (keyEvent->matches(QKeySequence::Redo) && editor_->redo())
                return true;
            if (keyEvent->matches(QKeySequence::Copy) && invokeQmlBoolean(root, "copyActiveSelection"))
                return true;
            if (keyEvent->matches(QKeySequence::Cut) && invokeQmlBoolean(root, "cutActiveSelection"))
                return true;
            if (keyEvent->matches(QKeySequence::Paste) && invokeQmlBoolean(root, "pasteClipboard"))
                return true;
        }
    } else if (event->type() == QEvent::InputMethod) {
        QObject *root = rootObject();
        if (invokeQmlBoolean(root, "documentHistoryOwnsFocus"))
            editor_->updateHistoryViewState(captureQmlEditorState(root), false);
    } else if (event->type() == QEvent::FocusIn) {
        if (!focusReported_) {
            focusReported_ = true;
            emit focusReceived();
        }
    } else if (event->type() == QEvent::FocusOut) {
        flushPendingEditorChanges();
        if (focusReported_) {
            focusReported_ = false;
            emit focusLost();
        }
    }
    const bool result = QQuickView::event(event);
    if (event->type() == QEvent::ApplicationPaletteChange || event->type() == QEvent::PaletteChange)
        updateClearColor();
    return result;
}

} // namespace AnyKeep
