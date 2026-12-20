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

void reportKeyboardTop(JNIEnv *, jclass, jlong generation, jint pixels)
{
    // Serialize posting to the QObject with its destructor, not merely
    // copying a QPointer that could become invalid before invokeMethod().
    const QMutexLocker lock(&callbackMutex);
    auto *owner = receiver;
    if (owner)
        QMetaObject::invokeMethod(owner, [owner, generation, pixels] {
            owner->updateKeyboardTop(generation, pixels);
        }, Qt::QueuedConnection);
}

void stopObserving(qint64 generation)
{
    if (!generation)
        return;
    QNativeInterface::QAndroidApplication::runOnAndroidMainThread([generation]() -> QVariant {
        QJniObject::callStaticMethod<void>(activityClass, "stopObservingKeyboard",
            "(Landroid/content/Context;J)V", QNativeInterface::QAndroidApplication::context().object(),
            jlong(generation));
        return {};
    });
}

#endif
} // namespace

namespace AnyKeep {

AndroidKeyboardInsets::AndroidKeyboardInsets(QObject *parent) : QObject(parent)
{
#ifdef Q_OS_ANDROID
    QJniEnvironment       env;
    const JNINativeMethod methods[] = { { const_cast<char *>("nativeKeyboardTopChanged"), const_cast<char *>("(JI)V"),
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
    stopObserving(generation_);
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
    disconnect(windowDestroyed_);
    stopObserving(generation_);
    ++generation_;
    if (available_ || keyboardTop_ != -1) {
        available_ = false;
        keyboardTop_ = -1;
        emit keyboardTopChanged();
    }
    window_ = window;
    if (!window_)
        return;
    windowDestroyed_ = connect(window_, &QObject::destroyed, this, [this] { observeWindow(nullptr); });
    // On Android, Qt's WId is the Java QtWindow view, not its integer ID.
    const QJniObject view(reinterpret_cast<jobject>(window_->winId()));
    if (!view.isValid())
        return;
    QNativeInterface::QAndroidApplication::runOnAndroidMainThread([view, generation = generation_]() -> QVariant {
        QJniObject::callStaticMethod<void>(activityClass, "observeKeyboard",
                                           "(Landroid/content/Context;Landroid/view/View;J)V",
                                           QNativeInterface::QAndroidApplication::context().object(), view.object(),
                                           jlong(generation));
        return {};
    });
#else
    Q_UNUSED(window)
#endif
}

void AndroidKeyboardInsets::updateKeyboardTop(qint64 generation, int pixels)
{
    if (!window_ || generation != generation_)
        return;
    const qreal top = pixels < 0 ? -1 : qreal(pixels) / window_->devicePixelRatio();
    if (available_ && keyboardTop_ == top)
        return;
    available_ = true;
    keyboardTop_ = top;
    emit keyboardTopChanged();
}

} // namespace AnyKeep
