#ifndef NOTEDIALOG_H
#define NOTEDIALOG_H

#include "note.h"

#include <QElapsedTimer>
#include <QHash>
#include <QPointer>
#include <QQuickView>
#include <QSet>
#include <QUuid>

namespace AnyKeep {

class DesktopEditorPlatformBackend;
class DesktopNoteActions;
class Main;
class NoteEditor;
class SpeechRecognitionController;

// Thin desktop window host. Editing, autosave, find, formatting, deletion UI,
// and toolbar composition live in the shared NoteEditorPane QML component.
class NoteDialog final : public QQuickView {
    Q_OBJECT
    Q_PROPERTY(bool alwaysOnTop READ alwaysOnTop NOTIFY alwaysOnTopChanged)
    Q_PROPERTY(bool pinAvailable READ pinAvailable CONSTANT)
    Q_PROPERTY(bool tutorial READ tutorial CONSTANT)

public:
    enum class Mode { Normal, Tutorial };

    explicit NoteDialog(const Note &note, Main *main, const QUuid &draftId = {}, Mode mode = Mode::Normal);
    ~NoteDialog() override;

    static NoteDialog         *findDialog(const QString &storageId, const QString &noteId);
    static QList<NoteDialog *> openDialogs();
    static void                shutdownQmlEngine();

    NoteEditor *editor() const { return editor_; }
    void        setText(const QString &text);
    void        registerWindowGeometry();
    void        show();
    bool        checkpoint();

    bool alwaysOnTop() const;
    bool pinAvailable() const;
    bool tutorial() const { return mode_ == Mode::Tutorial; }

    Q_INVOKABLE void requestClose();
    Q_INVOKABLE void openLinkedNote(const QString &storageId, const QString &noteId);
    Q_INVOKABLE bool trashNote();
    Q_INVOKABLE bool pinNote();
    Q_INVOKABLE void setAlwaysOnTop(bool enabled);
    Q_INVOKABLE void reportError(const QString &message);

signals:
    void alwaysOnTopChanged();
    void operationFailed(const QString &message);

protected:
    void closeEvent(QCloseEvent *event) override;
    bool event(QEvent *event) override;

private:
    QString currentWindowId() const;
    void    importLegacyWindowState();
    void    updateBackgroundColor();
    void    revealAfterInitialFrame();
    void    updateWindowTitle();
    void    saveGeometryState(bool remove = false);
    void    removeFromRegistry();
    void    flushEditorChanges();
    void    ensureWindowGeometryVisible();
    void    requestDeferredClose();
    int     insertionRowAt(const QPointF &position) const;

    Main                         *main_ { nullptr };
    NoteEditor                   *editor_ { nullptr };
    DesktopEditorPlatformBackend *platformBackend_ { nullptr };
    DesktopNoteActions           *desktopActions_ { nullptr };
    SpeechRecognitionController  *speechController_ { nullptr };
    QString                       windowId_; // see NoteWindowGeometryStore
    QPair<QString, QString>       registryKey_;
    bool                          trashRequested_ { false };
    bool                          pinning_ { false };
    bool                          closing_ { false };
    bool                          closeQueued_ { false };
    bool                          initialRevealPending_ { false };
    bool                          initialRevealDone_ { false };
    QElapsedTimer                 initialFrameTimer_;
    bool                          fileDragAccepted_ { false };
    bool                          imageDragAccepted_ { false };
    bool                          textDragAccepted_ { false };
    Mode                          mode_ { Mode::Normal };

    static QHash<QPair<QString, QString>, NoteDialog *> dialogs_;
    static QSet<NoteDialog *>                           allDialogs_;
};

} // namespace AnyKeep

#endif // NOTEDIALOG_H
