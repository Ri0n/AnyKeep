#pragma once

#include "settingscontroller.h"

#include <QPointer>
#include <QUrl>
#include <functional>
#include <memory>

class QNetworkAccessManager;
class QThread;

namespace AnyKeep {

struct ModelFile {
    QString name;
    QByteArray sha256;
    qint64 maxBytes;
};

struct ModelSpec {
    QString id;
    QString label;
    QString directory;
    QUrl baseUrl;
    QList<ModelFile> files;
};

// One independent download per model, shared by settings and all waiting jobs.
class ANYKEEP_EXPORT ManagedModel final : public QObject {
    Q_OBJECT
public:
    ~ManagedModel() override;
    const ModelSpec spec;
    bool installed() const;
    bool downloading() const;
    bool inUse() const;
    double progress() const;
    QString status() const;

    // Completion runs immediately for installed models and is disconnected
    // automatically if the requesting context goes away.
    void ensure(QObject *context, std::function<void(const QString &error)> completion);
    void startWorker(QThread *thread);
    void setError(const QString &message);
    void cancelDownload();
    void remove();

signals:
    void changed();
    void progressChanged();

private:
    friend class ModelManager;
    ManagedModel(ModelSpec spec, QNetworkAccessManager *network, QObject *parent);
    void fetchNext();
    void complete(const QString &error);
    void shutdown();
    Q_SIGNAL void downloadFinished(const QString &error);
    struct State;
    std::unique_ptr<State> d;
};

class ANYKEEP_EXPORT ModelManager final : public QObject {
public:
    ModelManager(QString settingsKey, const QList<ModelSpec> &catalog, QObject *parent = nullptr);
    ~ModelManager() override;
    ManagedModel *current() const;
    void shutdown();

private:
    friend class ModelSettings;
    const QString key_;
    QList<ManagedModel *> models_;
};

// Plugins can append their own fields and persist them in applyValues().
class ANYKEEP_EXPORT ModelSettings : public SettingsController {
    Q_OBJECT
public:
    ModelSettings(ModelManager *manager, const QString &label, const QString &description, QObject *parent);
    QVariant data(const QModelIndex &index, int role) const override;

protected:
    void addInstalledField();
    bool applyValues(const QVariantMap &values, QString *error) override;

private:
    ManagedModel *selected() const;
    void refresh();
    void refreshSummary();
    QPointer<ModelManager> manager_;
    int installedRow_ = -1;
    QStringList installed_;
    QString summary_;
};

} // namespace AnyKeep
