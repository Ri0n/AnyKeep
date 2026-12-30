#include "desktopdialogs.h"

#include <QEventLoop>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QDebug>
#include <memory>

namespace AnyKeep::DesktopDialogs {

class DialogRequest final : public QObject {
    Q_OBJECT
public:
    bool finished = false;
    int choice = -1;
    QUrl url;
    int filterIndex = -1;

    Q_INVOKABLE void completeChoice(int index)
    {
        if (finished)
            return;
        choice = index;
        finish();
    }
    Q_INVOKABLE void completeFile(const QUrl &file, int index)
    {
        if (finished)
            return;
        url = file;
        filterIndex = index;
        finish();
    }
    void finish()
    {
        if (!finished) {
            finished = true;
            emit completed();
        }
    }
signals:
    void completed();
};

static void runDialog(DialogRequest &request, const QString &source, QVariantMap properties, QWindow *parent)
{
    QQmlEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("desktopDialogRequest"), &request);
    QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/") + source));
    if (!parent)
        parent = QGuiApplication::focusWindow();
    if (source == QStringLiteral("DesktopChoiceDialog.qml")) {
        properties.insert(QStringLiteral("transientParent"), QVariant::fromValue(parent));
        properties.insert(QStringLiteral("modality"), int(parent ? Qt::WindowModal : Qt::ApplicationModal));
    } else {
        properties.insert(QStringLiteral("parentWindow"), QVariant::fromValue(parent));
        properties.insert(QStringLiteral("modality"), int(parent ? Qt::WindowModal : Qt::ApplicationModal));
    }
    std::unique_ptr<QObject> dialog(component.createWithInitialProperties(properties));
    if (!dialog) {
        qWarning() << "Could not create desktop dialog:" << component.errors();
        return;
    }

    QEventLoop loop;
    QObject::connect(&request, &DialogRequest::completed, &loop, &QEventLoop::quit);
    QObject::connect(qGuiApp, &QCoreApplication::aboutToQuit, &loop, &QEventLoop::quit);
    if (auto *window = qobject_cast<QWindow *>(dialog.get())) {
        QObject::connect(window, &QWindow::visibleChanged, &loop, [&](bool visible) {
            if (!visible)
                request.finish();
        });
        window->show();
        window->requestActivate();
    } else if (!QMetaObject::invokeMethod(dialog.get(), "open")) {
        qWarning() << "Could not open desktop dialog:" << source;
        return;
    }
    if (!request.finished && dialog->property("visible").toBool())
        loop.exec();
}

int choose(const QString &title, const QString &message, const QStringList &choices, int defaultChoice, QWindow *parent)
{
    DialogRequest request;
    runDialog(request, QStringLiteral("DesktopChoiceDialog.qml"),
              {{QStringLiteral("title"), title}, {QStringLiteral("message"), message},
               {QStringLiteral("choices"), choices}, {QStringLiteral("defaultChoice"), defaultChoice}}, parent);
    return request.choice;
}

bool question(QWindow *parent, const QString &title, const QString &message)
{
    return choose(title, message, {QObject::tr("Yes"), QObject::tr("No")}, 0, parent) == 0;
}

void warning(QWindow *parent, const QString &title, const QString &message)
{
    choose(title, message, {QObject::tr("OK")}, 0, parent);
}

static QString fileName(QWindow *parent, const QString &title, const QString &path, const QString &filters,
                        bool save, QString *selectedFilter)
{
    DialogRequest request;
    const auto names = filters.isEmpty() ? QStringList{QObject::tr("All files (*)")}
                                         : filters.split(QStringLiteral(";;"), Qt::SkipEmptyParts);
    QFileInfo info(path);
    QVariantMap props{{QStringLiteral("title"), title}, {QStringLiteral("nameFilters"), names},
                      {QStringLiteral("saving"), save},
                      {QStringLiteral("filterIndex"), selectedFilter ? qMax(0, int(names.indexOf(*selectedFilter))) : 0}};
    if (!path.isEmpty()) {
        props.insert(QStringLiteral("currentFolder"), QUrl::fromLocalFile(info.isDir() ? info.absoluteFilePath()
                                                                                      : info.absolutePath()));
        if (!info.isDir())
            props.insert(QStringLiteral("selectedFile"), QUrl::fromLocalFile(info.absoluteFilePath()));
    }
    runDialog(request, QStringLiteral("DesktopFileDialog.qml"), props, parent);
    if (selectedFilter && request.filterIndex >= 0 && request.filterIndex < names.size())
        *selectedFilter = names.at(request.filterIndex);
    return request.url.toLocalFile();
}

QString getOpenFileName(QWindow *parent, const QString &title, const QString &path, const QString &filters)
{
    return fileName(parent, title, path, filters, false, nullptr);
}

QString getSaveFileName(QWindow *parent, const QString &title, const QString &path, const QString &filters,
                        QString *selectedFilter)
{
    return fileName(parent, title, path, filters, true, selectedFilter);
}

QUrl chooseDirectory(QWindow *parent, const QString &title, const QUrl &directory)
{
    DialogRequest request;
    QVariantMap props{{QStringLiteral("title"), title}};
    if (directory.isValid())
        props.insert(QStringLiteral("currentFolder"), directory);
    runDialog(request, QStringLiteral("DesktopFolderDialog.qml"), props, parent);
    return request.url;
}

}

#include "desktopdialogs.moc"
