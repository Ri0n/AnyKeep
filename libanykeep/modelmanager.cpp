#include "modelmanager.h"
#include "modeldownload_p.h"

#include <QSettings>
#include <QThread>
#include <QTimer>

namespace AnyKeep {
namespace {
bool available(const QString &path, const ModelFile &file)
{
    const QFileInfo info(path);
    return info.isFile() && info.size() > 0 && info.size() <= file.maxBytes;
}
} // namespace

struct ManagedModel::State {
    QNetworkAccessManager *network;
    ModelDownload transfer;
    QString error;
    double progress = -1;
    int workers = 0;
    bool downloading = false;
};

ManagedModel::ManagedModel(ModelSpec definition, QNetworkAccessManager *network, QObject *parent)
    : QObject(parent), spec(std::move(definition)), d(std::make_unique<State>())
{
    d->network = network;
}

ManagedModel::~ManagedModel() = default;

bool ManagedModel::installed() const
{
    for (const auto &file : spec.files)
        if (!available(QDir(spec.directory).filePath(file.name), file))
            return false;
    return !spec.files.isEmpty();
}

bool ManagedModel::downloading() const { return d->downloading; }
bool ManagedModel::inUse() const { return d->workers > 0; }
double ManagedModel::progress() const { return d->progress; }

QString ManagedModel::status() const
{
    if (!downloading())
        return d->error;
    return progress() < 0 ? tr("Downloading %1…").arg(spec.label)
                          : tr("Downloading %1 — %2%").arg(spec.label).arg(int(progress() * 100));
}

void ManagedModel::ensure(QObject *context, std::function<void(const QString &)> completion)
{
    if (!downloading() && installed()) {
        if (completion)
            completion({});
        return;
    }
    if (completion)
        connect(this, &ManagedModel::downloadFinished, context, std::move(completion), Qt::SingleShotConnection);
    if (downloading())
        return;
    d->downloading = true;
    d->error.clear();
    QTimer::singleShot(0, this, [this] {
        if (downloading() && !d->transfer.active())
            fetchNext();
    });
    emit changed();
}

void ManagedModel::fetchNext()
{
    for (const auto &file : spec.files) {
        const auto path = QDir(spec.directory).filePath(file.name);
        if (available(path, file))
            continue;
        d->progress = -1;
        d->transfer.start(*d->network, spec.baseUrl.resolved(QUrl(file.name)), path, file.maxBytes, file.sha256,
            [this](qint64 received, qint64 total) {
                d->progress = total > 0 ? qBound(0., double(received) / double(total), 1.) : -1;
                emit progressChanged();
            }, [this](ModelDownload::Result result) {
                switch (result) {
                case ModelDownload::Saved: return fetchNext();
                case ModelDownload::FolderError: return complete(tr("Cannot create the model folder."));
                case ModelDownload::WriteError: return complete(tr("Cannot save the model."));
                case ModelDownload::NetworkError: return complete(tr("Model download failed. Check the connection and try again."));
                case ModelDownload::DigestError: return complete(tr("The downloaded model failed verification."));
                }
            });
        return;
    }
    complete({});
}

void ManagedModel::complete(const QString &error)
{
    d->transfer.cancel();
    d->downloading = false;
    d->progress = -1;
    d->error = error;
    emit downloadFinished(error);
    emit changed();
}

void ManagedModel::cancelDownload()
{
    if (downloading())
        complete(tr("Model download cancelled."));
}

void ManagedModel::remove()
{
    if (downloading() || inUse())
        return;
    d->error.clear();
    for (const auto &file : spec.files) {
        QFile target(QDir(spec.directory).filePath(file.name));
        if (target.exists() && !target.remove())
            d->error = tr("Cannot delete the model: %1").arg(target.errorString());
    }
    emit changed();
}

void ManagedModel::setError(const QString &message)
{
    d->error = message;
    emit changed();
}

void ManagedModel::startWorker(QThread *thread)
{
    // A cancelled job can disappear before its native inference thread stops.
    // Keep deletion disabled until the thread itself has finished.
    thread->setParent(this);
    ++d->workers;
    connect(thread, &QThread::finished, this, [this] {
        --d->workers;
        emit changed();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
    emit changed();
}

void ManagedModel::shutdown()
{
    cancelDownload();
    for (auto *thread : findChildren<QThread *>(QString(), Qt::FindDirectChildrenOnly)) {
        thread->requestInterruption();
        thread->wait();
    }
}

ModelManager::ModelManager(QString settingsKey, const QList<ModelSpec> &catalog, QObject *parent)
    : QObject(parent), key_(std::move(settingsKey))
{
    Q_ASSERT(!catalog.isEmpty());
    auto *network = new QNetworkAccessManager(this);
    for (const auto &spec : catalog)
        models_.append(new ManagedModel(spec, network, this));
}

ModelManager::~ModelManager() { shutdown(); }

ManagedModel *ModelManager::current() const
{
    const auto id = QSettings().value(key_).toString();
    for (auto *model : models_)
        if (model->spec.id == id)
            return model;
    return models_.first();
}

void ModelManager::shutdown()
{
    for (auto *model : std::as_const(models_))
        model->shutdown();
}

ModelSettings::ModelSettings(ModelManager *manager, const QString &label, const QString &description, QObject *parent)
    : SettingsController(parent), manager_(manager)
{
    QVariantList options;
    for (auto *model : manager->models_) {
        options.append(model->spec.label);
        connect(model, &ManagedModel::changed, this, &ModelSettings::refresh);
        connect(model, &ManagedModel::progressChanged, this, [this, model] {
            if (model == selected())
                emit dataChanged(index(0), index(0), { FieldProgressRole, DescriptionRole });
            else
                refreshSummary();
        });
    }
    addField({ QStringLiteral("model"), label, description, Choice, manager->current()->spec.label, options });
    connect(this, &SettingsController::dataChanged, this,
            [this](const QModelIndex &first, const QModelIndex &, const QList<int> &roles) {
        if (first.row() == 0 && roles.contains(FieldValueRole))
            refresh();
    });
    connect(this, &SettingsController::fieldActionRequested, this, [this](int row) {
        auto *model = selected();
        if (row || !model || model->inUse())
            return;
        if (model->downloading())
            return model->cancelDownload();
        // Never turn a stale Download click into deletion.
        const bool installed = model->installed();
        if (installed_.contains(model->spec.label) != installed)
            return refresh();
        if (installed)
            return model->remove();
        model->ensure(this, {});
    });
    refresh();
}

void ModelSettings::addInstalledField()
{
    installedRow_ = rowCount();
    addField({ QStringLiteral("installed"), tr("Downloaded models"), {}, ReadOnly });
}

ManagedModel *ModelSettings::selected() const
{
    if (manager_) {
        const auto label = value(QStringLiteral("model")).toString();
        for (auto *model : manager_->models_)
            if (model->spec.label == label)
                return model;
    }
    return nullptr;
}

void ModelSettings::refresh()
{
    if (!manager_)
        return;
    QStringList installed;
    for (auto *model : manager_->models_)
        if (model->installed())
            installed.append(model->spec.label);
    installed_ = installed;
    refreshSummary();
    emit dataChanged(index(0), index(0), { FieldActionRole, FieldProgressRole, DescriptionRole });
}

void ModelSettings::refreshSummary()
{
    auto lines = installed_;
    // A download started before Apply can outlive both the draft choice
    // and the form. Keep it visible when another model is selected.
    for (auto *model : manager_->models_)
        if (model->downloading() && model != selected())
            lines.append(model->status());
    const auto summary = lines.isEmpty() ? tr("None yet") : lines.join(QLatin1Char('\n'));
    if (summary_ != summary) {
        summary_ = summary;
        if (installedRow_ >= 0)
            emit dataChanged(index(installedRow_), index(installedRow_), { FieldValueRole });
    }
}

QVariant ModelSettings::data(const QModelIndex &idx, int role) const
{
    if (idx.isValid() && idx.row() == installedRow_ && role == FieldValueRole)
        return summary_;
    if (idx.row() == 0) {
        auto *model = selected();
        if (model && role == FieldProgressRole && model->downloading())
            return model->progress();
        if (model && role == DescriptionRole && !model->status().isEmpty())
            return model->status();
        if (model && role == FieldActionRole) {
            const auto label = model->downloading() ? tr("Cancel download")
                : installed_.contains(model->spec.label) ? tr("Delete") : tr("Download");
            return QVariantMap { { QStringLiteral("text"), label }, { QStringLiteral("enabled"), !model->inUse() } };
        }
    }
    return SettingsController::data(idx, role);
}

bool ModelSettings::applyValues(const QVariantMap &, QString *)
{
    auto *model = selected();
    if (!model)
        return false;
    QSettings().setValue(manager_->key_, model->spec.id);
    return true;
}

} // namespace AnyKeep
