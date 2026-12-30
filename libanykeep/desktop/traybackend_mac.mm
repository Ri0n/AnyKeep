#include "traybackend.h"

#include <QAction>
#include <QBuffer>
#include <QPixmap>
#include <QPointer>
#include <QVector>

#import <AppKit/AppKit.h>

@interface AnyKeepTrayTarget : NSObject <NSUserNotificationCenterDelegate> {
@public
    AnyKeep::DesktopTrayIcon *owner;
    QList<QPointer<QAction>> actions;
    NSString *notificationId;
}
- (void)activate:(id)sender;
- (void)menuAction:(NSMenuItem *)sender;
@end

@implementation AnyKeepTrayTarget
- (void)activate:(id)sender
{
    Q_UNUSED(sender)
    emit owner->activated(AnyKeep::DesktopTrayIcon::Trigger);
}
- (void)menuAction:(NSMenuItem *)sender
{
    const auto index = qsizetype(sender.tag);
    if (index >= 0 && index < actions.size() && actions[index])
        actions[index]->trigger();
}
- (BOOL)userNotificationCenter:(NSUserNotificationCenter *)center shouldPresentNotification:(NSUserNotification *)notification
{
    Q_UNUSED(center)
    return [notification.identifier isEqualToString:notificationId];
}
- (void)userNotificationCenter:(NSUserNotificationCenter *)center didActivateNotification:(NSUserNotification *)notification
{
    if ([notification.identifier isEqualToString:notificationId]) {
        [center removeDeliveredNotification:notification];
        emit owner->messageClicked();
    }
}
- (void)dealloc
{
    [notificationId release];
    [super dealloc];
}
@end

namespace AnyKeep {
namespace {

NSString *nativeString(const QString &value)
{
    return [NSString stringWithUTF8String:value.toUtf8().constData()];
}

NSImage *nativeIcon(const QIcon &icon, int size)
{
    if (icon.isNull())
        return nil;
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!icon.pixmap(size * 2, size * 2).save(&buffer, "PNG"))
        return nil;
    NSData *data = [NSData dataWithBytes:png.constData() length:png.size()];
    NSImage *image = [[[NSImage alloc] initWithData:data] autorelease];
    [image setSize:NSMakeSize(size, size)];
    return image;
}

QString menuText(QString title)
{
    // QAction uses '&' for mnemonics; macOS menus do not.
    QString result;
    for (qsizetype i = 0; i < title.size(); ++i) {
        if (title[i] == '&') {
            if (i + 1 < title.size() && title[i + 1] == '&')
                ++i;
            else
                continue;
        }
        result += title[i];
    }
    return result;
}

class MacTray final : public TrayBackend {
public:
    explicit MacTray(DesktopTrayIcon *owner) : TrayBackend(owner), target_([[AnyKeepTrayTarget alloc] init])
    {
        target_->owner = owner;
        [[NSUserNotificationCenter defaultUserNotificationCenter] setDelegate:target_];
    }

    ~MacTray() override
    {
        clearConnections();
        if (item_) {
            [[NSStatusBar systemStatusBar] removeStatusItem:item_];
            [item_ release];
        }
        [menu_ release];
        auto *center = [NSUserNotificationCenter defaultUserNotificationCenter];
        if ([center delegate] == target_)
            [center setDelegate:nil];
        [target_ release];
    }

    void show() override
    {
        if (item_)
            return;
        item_ = [[[NSStatusBar systemStatusBar] statusItemWithLength:NSSquareStatusItemLength] retain];
        [[item_ button] setTarget:target_];
        [[item_ button] setAction:@selector(activate:)];
        if (menu_)
            [item_ setMenu:menu_];
        setIcon(icon_);
        setToolTip(toolTip_);
    }

    bool isAvailable() const override { return item_ != nil; }

    void setIcon(const QIcon &icon) override
    {
        icon_ = icon;
        if (item_)
            [[item_ button] setImage:nativeIcon(icon, 18)];
    }

    void setToolTip(const QString &text) override
    {
        toolTip_ = text;
        if (item_)
            [[item_ button] setToolTip:nativeString(text)];
    }

    bool setMenuActions(const QList<QAction *> &actions) override
    {
        clearConnections();
        target_->actions.clear();
        NSMenu *menu = [[NSMenu alloc] initWithTitle:@""];
        [menu setAutoenablesItems:NO];
        for (auto *action : actions) {
            if (!action) {
                [menu addItem:[NSMenuItem separatorItem]];
                continue;
            }
            NSMenuItem *entry = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(menuAction:) keyEquivalent:@""];
            entry.target = target_;
            entry.tag = NSInteger(target_->actions.size());
            target_->actions.append(action);
            const auto sync = [action, entry] {
                entry.title = nativeString(menuText(action->text()));
                entry.enabled = action->isEnabled();
                entry.hidden = !action->isVisible();
                entry.image = nativeIcon(action->icon(), 16);
                entry.state = action->isChecked() ? NSControlStateValueOn : NSControlStateValueOff;
            };
            sync();
            connections_.append(QObject::connect(action, &QAction::changed, owner_, sync));
            [menu addItem:entry];
            [entry release];
        }
        if (item_)
            [item_ setMenu:menu];
        [menu_ release];
        menu_ = menu;
        return true;
    }

    void showMessage(const QString &title, const QString &message, bool, int) override
    {
        // This AppKit notification API still exists on the supported macOS
        // versions; legacy tray notification activation works without Qt.
        auto *center = [NSUserNotificationCenter defaultUserNotificationCenter];
        auto *notification = [[NSUserNotification alloc] init];
        notification.title = nativeString(title);
        notification.informativeText = nativeString(message);
        notification.identifier = [[NSUUID UUID] UUIDString];
        [target_->notificationId release];
        target_->notificationId = [notification.identifier copy];
        [center deliverNotification:notification];
        [notification release];
    }

private:
    void clearConnections()
    {
        for (const auto &connection : connections_)
            QObject::disconnect(connection);
        connections_.clear();
    }

    AnyKeepTrayTarget *target_;
    NSStatusItem *item_ = nil;
    NSMenu *menu_ = nil;
    QVector<QMetaObject::Connection> connections_;
    QIcon icon_;
    QString toolTip_;
};

} // namespace

std::unique_ptr<TrayBackend> createTrayBackend(DesktopTrayIcon *owner)
{
    return std::make_unique<MacTray>(owner);
}

} // namespace AnyKeep
