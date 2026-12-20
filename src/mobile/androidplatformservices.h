#ifndef ANYKEEP_ANDROIDPLATFORMSERVICES_H
#define ANYKEEP_ANDROIDPLATFORMSERVICES_H

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>
#include <functional>

class QJniObject;

namespace AnyKeep {

struct SharedInputFile {
    QByteArray data;
    QString    name;
    QString    mediaType;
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
    bool takePendingShare(QList<SharedInputFile> *files, QString *text);
    void setKeepScreenOn(bool enabled);

signals:
    void speechRecognized(const QString &text);
    void imageSelected(const QByteArray &data, const QString &name, const QString &mediaType);
    void fileSelected(const QByteArray &data, const QString &name, const QString &mediaType);
    void operationFailed(const QString &message);
    void exportCompleted();
    void backupDocumentSelected(const QUrl &url, bool exporting, bool directory);
    void shareIntentAvailable();

private:
#ifdef Q_OS_ANDROID
    friend class AndroidShareIntentListener;
    bool handleAndroidShareIntent(const QJniObject &intent);
    void clearActivityShareIntent();
#endif
    bool                   requestDocument(const QString &fileName, bool directory, bool write, const QString &mimeType,
                                           std::function<void(QUrl)> selected);
    bool                   backupPickerPending_ { false };
    bool                   keepScreenOn_ { false };
    QList<SharedInputFile> pendingSharedFiles_;
    QString                pendingSharedText_;
    bool                   pendingShareAvailable_ { false };
#ifdef Q_OS_ANDROID
    AndroidShareIntentListener *newIntentListener_ { nullptr };
#endif
};

} // namespace AnyKeep

#endif // ANYKEEP_ANDROIDPLATFORMSERVICES_H
