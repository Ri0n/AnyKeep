#ifndef ANYKEEP_ANDROIDPLATFORMSERVICES_H
#define ANYKEEP_ANDROIDPLATFORMSERVICES_H

#include <QObject>
#include <QUrl>
#include <functional>

namespace AnyKeep {

class AndroidPlatformServices final : public QObject {
    Q_OBJECT

public:
    explicit AndroidPlatformServices(QObject *parent = nullptr);

    bool speechRecognitionAvailable() const;
    bool homeScreenShortcutAvailable() const;

    bool shareText(const QString &title, const QString &text);
    bool exportData(const QString &fileName, const QString &mimeType, const QByteArray &contents);
    bool requestBackupDocument(const QString &fileName, bool directory = false, bool write = false);
    bool requestMediaExport(const QString &fileName, const QString &mimeType, std::function<void(QUrl)> selected);
    bool requestSpeechRecognition(const QString &language = {});
    bool requestImage();
    bool requestFile();
    bool requestPhoto();
    bool addHomeScreenShortcut(const QString &storageId, const QString &noteId, const QString &title);
    QUrl pendingLaunchUrl() const;
    void setKeepScreenOn(bool enabled);

signals:
    void speechRecognized(const QString &text);
    void imageSelected(const QByteArray &data, const QString &name, const QString &mediaType);
    void fileSelected(const QByteArray &data, const QString &name, const QString &mediaType);
    void operationFailed(const QString &message);
    void exportCompleted();
    void backupDocumentSelected(const QUrl &url, bool exporting, bool directory);

private:
    bool requestDocument(const QString &fileName, bool directory, bool write, const QString &mimeType,
                         std::function<void(QUrl)> selected);
    bool backupPickerPending_ { false };
    bool keepScreenOn_ { false };
};

} // namespace AnyKeep

#endif // ANYKEEP_ANDROIDPLATFORMSERVICES_H
