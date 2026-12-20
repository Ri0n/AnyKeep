#include <QGuiApplication>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QTranslator>

#include "editorcursorcontroller.h"
#include "localmediaimageprovider.h"
#include "localmediastore.h"
#include "mobileapplication.h"
#ifdef Q_OS_ANDROID
#include "androidkeyboardinsets.h"
#endif
#include "pluginiconimageprovider.h"
#include "qcainitializer.h"
#include "storageiconimageprovider.h"
#include "themediconimageprovider.h"

int main(int argc, char *argv[])
{
#ifdef ANYKEEP_ANDROID_FORCE_XMPP_XML_LOG
    // Android cannot conveniently inject an environment variable into an app
    // spawned by Zygote. Keep the existing sanitizer and enable this only for
    // an explicitly configured debug APK.
    qputenv("ANYKEEP_XMPP_XML_LOG", "1");
#endif
    QGuiApplication         application(argc, argv);
    AnyKeep::QcaInitializer qca;
    QCoreApplication::setOrganizationName(QStringLiteral("R-Soft"));
    QCoreApplication::setApplicationName(QStringLiteral("AnyKeep"));
    QGuiApplication::setApplicationDisplayName(QStringLiteral("AnyKeep"));
    if (!AnyKeep::LocalMediaStore::lockProfile()) {
        qCritical("Could not lock the AnyKeep data directory.");
        return 1;
    }

    // The shared catalog covers C++, QML and the mobile shell. Install it
    // before constructing the application objects and loading Main.qml.
    const QLocale locale = QLocale::system();
    QTranslator   translator;
    if (translator.load(locale, QStringLiteral("anykeep"), QStringLiteral("_"), QStringLiteral(":/i18n")))
        application.installTranslator(&translator);

    AnyKeep::MobileApplication mobileApplication;
#ifdef Q_OS_ANDROID
    AnyKeep::AndroidKeyboardInsets nativeKeyboardInsets;
#endif
    QQmlApplicationEngine engine;
    AnyKeep::installLocalMediaImageProvider(&engine);
    AnyKeep::installPluginIconImageProvider(&engine);
    AnyKeep::installStorageIconImageProvider(&engine);
    AnyKeep::installThemedIconImageProvider(&engine);
    AnyKeep::installEditorCursorController(engine.rootContext());
    engine.rootContext()->setContextProperty(QStringLiteral("mobileApp"), &mobileApplication);
#ifdef Q_OS_ANDROID
    engine.rootContext()->setContextProperty(QStringLiteral("nativeKeyboardInsets"), &nativeKeyboardInsets);
#endif
    engine.load(QUrl(QStringLiteral("qrc:/qt/qml/AnyKeep/Mobile/Main.qml")));

    if (engine.rootObjects().isEmpty())
        return 1;
#ifdef Q_OS_ANDROID
    if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
        nativeKeyboardInsets.observeWindow(window);
#endif
    return application.exec();
}
