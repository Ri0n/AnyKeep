#include "printservice.h"

#include "desktopdialogs.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QPdfWriter>
#include <QPointer>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QTextDocument>
#include <QWindow>

#if defined(ANYKEEP_DBUS_AVAILABLE) && !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusUnixFileDescriptor>
#include <QUuid>
#include <functional>
#include <utility>
#endif

namespace AnyKeep {

bool writePrintPdf(QTextDocument &document, const QString &path, QString *error)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        *error = file.errorString();
        return false;
    }
    {
        QPdfWriter writer(&file);
        writer.setResolution(96);
        writer.setTitle(document.metaInformation(QTextDocument::DocumentTitle));
        document.print(&writer);
    }
    if (file.error() != QFileDevice::NoError || file.pos() == 0 || !file.commit()) {
        *error = file.errorString();
        return false;
    }
    return true;
}

#if defined(ANYKEEP_DBUS_AVAILABLE) && !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
namespace {

constexpr auto portal = "org.freedesktop.portal.Desktop";
constexpr auto portalPath = "/org/freedesktop/portal/desktop";
constexpr auto requestInterface = "org.freedesktop.portal.Request";

// The portal may respond before the method reply is delivered. Subscribe to
// the documented token-derived path before sending the request. Own a copy of
// the open PDF descriptor until the call has been delivered to the portal.
class PortalPrintRequest final : public QObject {
    Q_OBJECT
public:
    using Finished = std::function<void(PrintOutcome)>;
    explicit PortalPrintRequest(Finished finished) :
        QObject(qGuiApp), finished_(std::move(finished))
    {
    }

    void start(const QString &path, QWindow *window)
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            finish({PrintResult::Failed, file.errorString()});
            return;
        }
        QDBusUnixFileDescriptor descriptor(file.handle());
        if (!bus_.isConnected() || !descriptor.isValid() || !bus_.connectionCapabilities().testFlag(QDBusConnection::UnixFileDescriptorPassing)) {
            finish({PrintResult::Unavailable, {}});
            return;
        }
        QString sender = bus_.baseService().mid(1);
        sender.replace('.', '_');
        const auto token = QStringLiteral("anykeep_") + QUuid::createUuid().toString(QUuid::Id128);
        requestPath_ = QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);
        if (!subscribe()) {
            finish({PrintResult::Unavailable, {}});
            return;
        }
        QString parent;
        if (window && QGuiApplication::platformName() == QStringLiteral("xcb"))
            parent = QStringLiteral("x11:%1").arg(window->winId(), 0, 16);
        const QVariantMap options {{QStringLiteral("handle_token"), token}, {QStringLiteral("modal"), true}};
        auto call = QDBusMessage::createMethodCall(QLatin1String(portal), QLatin1String(portalPath),
                                                    QStringLiteral("org.freedesktop.portal.Print"), QStringLiteral("Print"));
        call << parent << tr("Print Note") << QVariant::fromValue(descriptor) << options;
        auto *watcher = new QDBusPendingCallWatcher(bus_.asyncCall(call), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher] {
            QDBusPendingReply<QDBusObjectPath> reply = *watcher;
            watcher->deleteLater();
            if (done_)
                return;
            if (reply.isError()) {
                // No print job was accepted; the caller may offer a PDF.
                finish({PrintResult::Unavailable, reply.error().message()});
                return;
            }
            const auto actualPath = reply.value().path();
            if (actualPath != requestPath_) {
                unsubscribe();
                requestPath_ = actualPath;
                if (!subscribe())
                    finish({PrintResult::Failed, tr("Could not track the system print request.")});
            }
        });
    }

private slots:
    void response(uint code, const QVariantMap &)
    {
        if (code == 0)
            finish({PrintResult::Completed, {}});
        else if (code == 1)
            finish({PrintResult::Cancelled, {}});
        else
            finish({PrintResult::Failed, tr("The system print request failed.")});
    }

private:
    bool subscribe()
    {
        return bus_.connect(QLatin1String(portal), requestPath_, QLatin1String(requestInterface),
                            QStringLiteral("Response"), this, SLOT(response(uint,QVariantMap)));
    }
    void unsubscribe()
    {
        bus_.disconnect(QLatin1String(portal), requestPath_, QLatin1String(requestInterface),
                        QStringLiteral("Response"), this, SLOT(response(uint,QVariantMap)));
    }
    void finish(PrintOutcome outcome)
    {
        if (done_)
            return;
        done_ = true;
        unsubscribe();
        finished_(std::move(outcome));
        deleteLater();
    }

    QDBusConnection bus_ = QDBusConnection::sessionBus();
    QString requestPath_;
    Finished finished_;
    bool done_ = false;
};

} // namespace
#endif

PrintService::PrintService(QObject *parent) : QObject(parent) {}

bool PrintService::print(QTextDocument &document, QWindow *parentWindow)
{
#ifdef Q_OS_WIN
    const auto native = printNativeDocument(document, parentWindow);
    if (native.result == PrintResult::Completed)
        return true;
    if (native.result == PrintResult::Cancelled)
        return false;
    if (native.result == PrintResult::Failed) {
        emit failed(native.error);
        return false;
    }
#endif

    // A viewer may open the file asynchronously. Print documents belong to a
    // private directory and survive until the application exits.
    static QTemporaryDir directory;
    if (!directory.isValid()) {
        emit failed(tr("Could not create a temporary print directory."));
        return false;
    }
    QTemporaryFile temporary(directory.filePath(QStringLiteral("note-XXXXXX.pdf")));
    temporary.setAutoRemove(false);
    if (!temporary.open()) {
        emit failed(tr("Could not create a temporary PDF: %1").arg(temporary.errorString()));
        return false;
    }
    const QString path = temporary.fileName();
    temporary.close();

    QString error;
    if (!writePrintPdf(document, path, &error)) {
        QFile::remove(path);
        emit failed(tr("Could not write PDF: %1").arg(error));
        return false;
    }

#ifdef Q_OS_MACOS
    const auto outcome = printNativePdf(path);
    if (outcome.result != PrintResult::Unavailable) {
        QFile::remove(path);
        if (outcome.result == PrintResult::Failed)
            emit failed(outcome.error);
        return outcome.result == PrintResult::Completed;
    }
#elif defined(ANYKEEP_DBUS_AVAILABLE) && !defined(Q_OS_WIN)
    const QPointer<PrintService> self(this);
    const QPointer<QWindow> window(parentWindow);
    auto *request = new PortalPrintRequest([self, window, path](PrintOutcome outcome) {
        if (self && outcome.result == PrintResult::Unavailable) {
            self->offerPdfFallback(path, window);
            return;
        }
        QFile::remove(path);
        if (self && outcome.result == PrintResult::Failed)
            emit self->failed(outcome.error);
    });
    request->start(path, parentWindow);
    return true;
#endif
    return offerPdfFallback(path, parentWindow);
}

bool PrintService::offerPdfFallback(const QString &path, QWindow *parentWindow)
{
    const int choice = DesktopDialogs::choose(tr("Print Note"),
        tr("System printing is unavailable. Open a printable PDF in the system viewer, or save it as a PDF file."),
        {tr("Open for printing"), tr("Save PDF"), tr("Cancel")}, 0, parentWindow);
    if (choice == 0) {
        if (QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
            return true;
        emit failed(tr("Could not open the PDF viewer."));
    } else if (choice == 1) {
        const auto output = DesktopDialogs::getSaveFileName(parentWindow, tr("Save PDF"),
            QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath(QStringLiteral("Note.pdf")),
            tr("PDF files (*.pdf)"));
        if (!output.isEmpty()) {
            QFile source(path);
            QSaveFile destination(output);
            if (source.open(QIODevice::ReadOnly) && destination.open(QIODevice::WriteOnly)) {
                const auto pdf = source.readAll();
                if (source.error() == QFileDevice::NoError && destination.write(pdf) == pdf.size() && destination.commit()) {
                    QFile::remove(path);
                    return true;
                }
            }
            emit failed(tr("Could not save the PDF."));
        }
    }
    QFile::remove(path);
    return false;
}

} // namespace AnyKeep

#if defined(ANYKEEP_DBUS_AVAILABLE) && !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
#include "printservice.moc"
#endif
