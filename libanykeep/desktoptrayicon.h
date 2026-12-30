#ifndef ANYKEEP_DESKTOPTRAYICON_H
#define ANYKEEP_DESKTOPTRAYICON_H

#include "anykeep_export.h"

#include <QIcon>
#include <QList>
#include <QObject>
#include <QRect>
#include <memory>

class QAction;

namespace AnyKeep {

// The native QtGui platform tray; no Qt Widgets or Qt.labs.platform fallback.
// Keep the QPA implementation private to this translation unit.
class ANYKEEP_EXPORT DesktopTrayIcon final : public QObject {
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
    bool setMenuActions(const QList<QAction *> &actions);
    void showMessage(const QString &title, const QString &message, bool error, int timeout = 10000);

signals:
    void activated(ActivationReason reason);
    void messageClicked();

private slots:
    void refreshXembed();
    void notificationInvoked(uint id, const QString &action);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

}

#endif
