#ifndef ANYKEEP_ANDROIDKEYBOARDINSETS_H
#define ANYKEEP_ANDROIDKEYBOARDINSETS_H

#include <QObject>
#include <QPointer>
#include <QWindow>

namespace AnyKeep {

// Reports the Android IME top edge in Qt window coordinates. On API 30+ a
// WindowInsetsAnimation callback provides per-frame geometry; older versions
// use the visible display frame. The native Qt window is observed without
// replacing Qt's own insets/input connection handling.
class AndroidKeyboardInsets final : public QObject {
    Q_OBJECT
    Q_PROPERTY(qreal keyboardTop READ keyboardTop NOTIFY keyboardTopChanged)
public:
    explicit AndroidKeyboardInsets(QObject *parent = nullptr);
    ~AndroidKeyboardInsets() override;

    void  observeWindow(QWindow *window);
    qreal keyboardTop() const { return keyboardTop_; }
    void  updateKeyboardTop(int pixels);

signals:
    void keyboardTopChanged();

private:
    QPointer<QWindow> window_;
    qreal             keyboardTop_ { -1 };
};

} // namespace AnyKeep

#endif
