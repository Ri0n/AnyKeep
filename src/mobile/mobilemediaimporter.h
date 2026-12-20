#ifndef ANYKEEP_MOBILEMEDIAIMPORTER_H
#define ANYKEEP_MOBILEMEDIAIMPORTER_H

#include "androidplatformservices.h"
#include "editorplatformbackend.h"

#include <atomic>
#include <functional>
#include <memory>

namespace AnyKeep {
class DialogService;

// One import coordinator for Android document pickers and incoming shares.
// Only the worker touches a provider or hashes/encrypts file contents.
class MobileMediaImporter final : public QObject {
    Q_OBJECT
public:
    using Completion = std::function<void(QList<MediaReference>, QString, bool cancelled)>;
    explicit MobileMediaImporter(DialogService *dialogs, QObject *parent = nullptr);
    ~MobileMediaImporter() override;
    bool busy() const { return bool(cancelled_); }
    QString progressText() const { return progressText_; }
    bool start(QList<SharedInputFile> files, Completion completion);
    void cancel();

signals:
    void changed();

private:
    void described(QList<SharedInputFile> files);
    void importFiles(EditorPlatformBackend::MediaFileImportMode mode);
    void finish(QList<MediaReference> files, QString error = {}, bool cancelled = false);
    DialogService *dialogs_;
    quint64 choiceId_ { 0 };
    QList<SharedInputFile> files_;
    std::shared_ptr<std::atomic_bool> cancelled_;
    Completion completion_;
    QString progressText_;
};
} // namespace AnyKeep
#endif
