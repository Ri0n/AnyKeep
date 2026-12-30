#ifndef ANYKEEP_DESKTOPTRAYICON_H
#define ANYKEEP_DESKTOPTRAYICON_H

#include <QIcon>
#include <QList>
#include <QObject>
#include <QRect>
#include <memory>

class QAction;

namespace AnyKeep {

// Platform adapters use stable OS interfaces, not Qt private platform APIs.
class TrayBackend;
class Q_DECL_HIDDEN DesktopTrayIcon final : public QObject {
    Q_OBJECT
public:
    enum ActivationReason { Unknown, Context, DoubleClick, Trigger, MiddleClick };
    Q_ENUM(ActivationReason)

    explicit DesktopTrayIcon(QObject *parent = nullptr);
    ~DesktopTrayIcon() override;
    void show();
    bool isAvailable() const;
    void setIcon(const QIcon &icon);
    void setToolTip(const QString &text);
    QRect geometry() const;
    bool isMenuTracking() const;
    bool setMenuActions(const QList<QAction *> &actions);
    void showMessage(const QString &title, const QString &message, bool error, int timeout = 10000);

signals:
    void activated(ActivationReason reason);
    void messageClicked();
    void menuClosed();

private:
    std::unique_ptr<TrayBackend> backend_;
};

}

#endif
