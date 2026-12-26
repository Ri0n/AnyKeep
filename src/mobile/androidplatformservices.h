#ifndef ANYKEEP_ANDROIDPLATFORMSERVICES_H
#define ANYKEEP_ANDROIDPLATFORMSERVICES_H

#include <QByteArray>
#include <QList>
#include <QQueue>
#include <memory>
#include <QObject>
#include <QString>
#include <QUrl>
#include <functional>

class QJniObject;
class QIODevice;

namespace AnyKeep {

struct SharedInputFile {
    QUrl uri;
    QString name;
    QString mediaType;
    qint64 size { -1 };
    QString localPath; // Only a verified, directly readable shared-storage file.
};

struct SharedInputRequest {
    QList<SharedInputFile> files;
    QString text;
    QString error;
};

class AndroidShareIntentListener;

class AndroidPlatformServices final : public QObject {
    Q_OBJECT

public:
    explicit AndroidPlatformServices(QObject *parent = nullptr);
    ~AndroidPlatformServices() override;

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
    bool hasPendingShare() const { return !pendingShares_.isEmpty(); }
    SharedInputRequest takePendingShare();
    // Call on a worker: providers may perform network I/O even for metadata.
    static bool describeInputFile(SharedInputFile *file, QString *error);
    static std::unique_ptr<QIODevice> openInputFile(const SharedInputFile &file);
    bool externalActivityPending() const { return externalActivities_ > 0; }
    bool screenLocked() const;
    void setKeepScreenOn(bool enabled);
    void performLongPressHaptic();

signals:
    void speechRecognized(const QString &text);
    void imageSelected(const QByteArray &data, const QString &name, const QString &mediaType);
    void fileSelected(const AnyKeep::SharedInputFile &file);
    void operationFailed(const QString &message);
    void exportCompleted();
    void backupDocumentSelected(const QUrl &url, bool exporting, bool directory);
    void shareIntentAvailable();
    void externalActivityFinished();

private:
#ifdef Q_OS_ANDROID
    friend class AndroidShareIntentListener;
    bool handleAndroidShareIntent(const QJniObject &intent);
    void collectInitialShare();
    void enqueueShare(SharedInputRequest request);
    void startExternalActivity(const QJniObject &intent, int requestCode,
                               std::function<void(int, int, const QJniObject &)> result = {});
#endif
    bool requestInputFile(const QString &mimeType);
    bool                   requestDocument(const QString &fileName, bool directory, bool write, const QString &mimeType,
                                           std::function<void(QUrl)> selected);
    bool                   backupPickerPending_ { false };
    bool                   keepScreenOn_ { false };
    QQueue<SharedInputRequest> pendingShares_;
    int externalActivities_ { 0 };
#ifdef Q_OS_ANDROID
    AndroidShareIntentListener *newIntentListener_ { nullptr };
#endif
};

} // namespace AnyKeep

#endif // ANYKEEP_ANDROIDPLATFORMSERVICES_H
