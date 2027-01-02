#pragma once

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QSaveFile>

#include <functional>
#include <memory>
#include <utility>

namespace AnyKeep {

// One streamed file. The owner can cancel silently or reuse the downloader
// for the next file from the completion callback.
class ModelDownload final : public QObject {
public:
    enum Result { Saved, FolderError, WriteError, NetworkError, DigestError };
    using Progress = std::function<void(qint64, qint64)>;
    using Completion = std::function<void(Result)>;

    ~ModelDownload() override { cancel(); }
    bool active() const { return bool(reply_); }

    void cancel()
    {
        if (auto *reply = reply_.data()) {
            reply_.clear();
            reply->disconnect(this);
            if (!reply->isFinished())
                reply->abort();
            reply->deleteLater();
        }
        file_.reset();
        done_ = {};
    }

    void start(QNetworkAccessManager &network, const QUrl &url, const QString &path, qint64 limit,
               const QByteArray &sha256, Progress progress, Completion done)
    {
        cancel();
        done_ = std::move(done);
        limit_ = limit;
        digest_.reset();
        if (!QDir().mkpath(QFileInfo(path).absolutePath()))
            return finish(FolderError);
        file_ = std::make_unique<QSaveFile>(path);
        if (!file_->open(QIODevice::WriteOnly))
            return finish(WriteError);

        QNetworkRequest request(url);
        request.setTransferTimeout(60000);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        reply_ = network.get(request);
        reply_->setReadBufferSize(512 * 1024);
        connect(reply_, &QIODevice::readyRead, this, [this] {
            if (!drain())
                finish(WriteError);
        });
        connect(reply_, &QNetworkReply::downloadProgress, this, std::move(progress));
        connect(reply_, &QNetworkReply::finished, this, [this, sha256] {
            if (!reply_ || reply_->error() != QNetworkReply::NoError
                || reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
                return finish(NetworkError);
            if (!drain())
                return finish(WriteError);
            if (digest_.result().toHex() != sha256)
                return finish(DigestError);
            finish(file_->commit() ? Saved : WriteError);
        });
    }

private:
    bool drain()
    {
        while (reply_ && reply_->bytesAvailable() > 0) {
            const auto data = reply_->read(256 * 1024);
            if (data.isEmpty() || file_->pos() + data.size() > limit_ || file_->write(data) != data.size())
                return false;
            digest_.addData(data);
        }
        return true;
    }
    void finish(Result result)
    {
        auto done = std::move(done_);
        cancel();
        if (done)
            done(result);
    }

    QPointer<QNetworkReply> reply_;
    std::unique_ptr<QSaveFile> file_;
    QCryptographicHash digest_ { QCryptographicHash::Sha256 };
    qint64 limit_ = 0;
    Completion done_;
};

} // namespace AnyKeep
