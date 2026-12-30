#ifndef DESKTOPNOTEEDITORHOST_H
#define DESKTOPNOTEEDITORHOST_H

#include <QPointer>
#include <QQuickView>

class QEvent;
class QMimeData;
class QPointF;

namespace AnyKeep {

class DesktopEditorPlatformBackend;
class NoteBlockModel;
class NoteEditor;

// Standalone Qt Quick fixture for editor regression tests. Production
// desktop notes use the same QQuickView presentation through NoteDialog.
class DesktopNoteEditorHost final : public QQuickView {
    Q_OBJECT

public:
    explicit DesktopNoteEditorHost(NoteEditor *editor, QWindow *parent = nullptr);
    ~DesktopNoteEditorHost() override;

    NoteEditor                   *editor() const;
    NoteBlockModel               *model() const;
    DesktopEditorPlatformBackend *platformBackend() const { return platformBackend_; }
    QQuickView                   *quickView() { return this; }

    void flushPendingEditorChanges();
    void insertText(const QString &text);
    void focusEditor();
    void insertTable();
    void insertList(int type);

signals:
    void focusReceived();
    void focusLost();

protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updateClearColor();
    void setWindowHovered(bool hovered);
    int  insertionRowAt(const QPointF &position) const;
    bool canAcceptImageDrop(const QMimeData *mimeData) const;
    bool handleImageDrop(const QMimeData *mimeData, int row);

    QPointer<NoteEditor>          editor_;
    DesktopEditorPlatformBackend *platformBackend_ { nullptr };
    bool                          fileDragAccepted_ { false };
    bool                          imageDragAccepted_ { false };
    bool                          textDragAccepted_ { false };
    bool                          focusReported_ { false };
};

} // namespace AnyKeep

#endif // DESKTOPNOTEEDITORHOST_H
