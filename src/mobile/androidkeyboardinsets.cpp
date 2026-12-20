#include "androidkeyboardinsets.h"

#include <QDebug>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QVariant>

#ifdef Q_OS_ANDROID
#include <QJniEnvironment>
#include <QJniObject>
#include <QtCore/qcoreapplication_platform.h>
#endif

namespace {
#ifdef Q_OS_ANDROID
constexpr auto                  activityClass = "com/github/ri0n/anykeep/AnyKeepActivity";
QMutex                          callbackMutex;
AnyKeep::AndroidKeyboardInsets *receiver = nullptr;

void reportKeyboardTop(JNIEnv *, jclass, jint pixels)
{
    QPointer<AnyKeep::AndroidKeyboardInsets> owner;
    {
        const QMutexLocker lock(&callbackMutex);
        owner = receiver;
    }
    if (!owner)
        return;
    QMetaObject::invokeMethod(
        owner.data(),
        [owner, pixels] {
            if (owner)
                owner->updateKeyboardTop(pixels);
        },
        Qt::QueuedConnection);
}
#endif
} // namespace

namespace AnyKeep {

AndroidKeyboardInsets::AndroidKeyboardInsets(QObject *parent) : QObject(parent)
{
#ifdef Q_OS_ANDROID
    QJniEnvironment       env;
    const JNINativeMethod methods[] = { { const_cast<char *>("nativeKeyboardTopChanged"), const_cast<char *>("(I)V"),
                                          reinterpret_cast<void *>(reportKeyboardTop) } };
    if (!env.registerNativeMethods(activityClass, methods, 1)) {
        qWarning() << "Could not register Android IME geometry observer";
        return;
    }
    const QMutexLocker lock(&callbackMutex);
    receiver = this;
#endif
}

AndroidKeyboardInsets::~AndroidKeyboardInsets()
{
#ifdef Q_OS_ANDROID
    {
        const QMutexLocker lock(&callbackMutex);
        if (receiver == this)
            receiver = nullptr;
    }
#endif
}

void AndroidKeyboardInsets::observeWindow(QWindow *window)
{
#ifdef Q_OS_ANDROID
    {
        const QMutexLocker lock(&callbackMutex);
        if (receiver != this)
            return;
    }
    window_ = window;
    if (!window_)
        return;
    // On Android, Qt's WId is the Java QtWindow view, not its integer ID.
    const QJniObject view(reinterpret_cast<jobject>(window_->winId()));
    if (!view.isValid())
        return;
    QNativeInterface::QAndroidApplication::runOnAndroidMainThread([view]() -> QVariant {
        QJniObject::callStaticMethod<void>(activityClass, "observeKeyboard",
                                           "(Landroid/content/Context;Landroid/view/View;)V",
                                           QNativeInterface::QAndroidApplication::context().object(), view.object());
        return {};
    });
#else
    Q_UNUSED(window)
#endif
}

void AndroidKeyboardInsets::updateKeyboardTop(int pixels)
{
    if (!window_)
        return;
    const qreal top = pixels < 0 ? -1 : qreal(pixels) / window_->devicePixelRatio();
    if (keyboardTop_ == top)
        return;
    keyboardTop_ = top;
    emit keyboardTopChanged();
}

} // namespace AnyKeep
