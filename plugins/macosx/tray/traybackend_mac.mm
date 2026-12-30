#include "traybackend.h"

#include <QAction>
#include <QBuffer>
#include <QHash>
#include <QPixmap>
#include <QPointer>
#include <QVector>

#import <AppKit/AppKit.h>
#import <UserNotifications/UserNotifications.h>
#import <dispatch/dispatch.h>

@interface ANYKEEP_TRAY_OBJC_CLASS : NSObject <NSMenuDelegate, UNUserNotificationCenterDelegate> {
@public
    AnyKeep::DesktopTrayIcon *owner;
    QHash<NSMenuItem *, QPointer<QAction>> actions;
    BOOL menuTracking;
    NSString *notificationId;
}
- (void)activate:(id)sender;
- (void)menuAction:(NSMenuItem *)sender;
@end

@implementation ANYKEEP_TRAY_OBJC_CLASS
- (void)activate:(id)sender
{
    Q_UNUSED(sender)
    if (owner)
        emit owner->activated(AnyKeep::DesktopTrayIcon::Trigger);
}
- (void)menuAction:(NSMenuItem *)sender
{
    // A native menu item can outlive the menu assigned to the status item.
    // Never resolve it by an index into a newer set of actions.
    const auto action = actions.value(sender);
    if (owner && action && action->isEnabled() && action->isVisible())
        action->trigger();
}
- (void)menuWillOpen:(NSMenu *)menu
{
    Q_UNUSED(menu)
    menuTracking = YES;
}
- (void)menuDidClose:(NSMenu *)menu
{
    Q_UNUSED(menu)
    menuTracking = NO;
    if (owner)
        emit owner->menuClosed();
}
- (void)userNotificationCenter:(UNUserNotificationCenter *)center
       willPresentNotification:(UNNotification *)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completionHandler
{
    Q_UNUSED(center)
    Q_UNUSED(notification)
    completionHandler(UNNotificationPresentationOptionBanner | UNNotificationPresentationOptionList);
}
- (void)userNotificationCenter:(UNUserNotificationCenter *)center
didReceiveNotificationResponse:(UNNotificationResponse *)response
         withCompletionHandler:(void (^)(void))completionHandler
{
    Q_UNUSED(center)
    // UserNotifications delegates are not necessarily called on the main
    // thread. Access the tray and its QAction callbacks only on that thread.
    dispatch_async(dispatch_get_main_queue(), ^{
        if (owner && [response.notification.request.identifier isEqualToString:notificationId]
            && [response.actionIdentifier isEqualToString:UNNotificationDefaultActionIdentifier])
            emit owner->messageClicked();
        completionHandler();
    });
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
    explicit MacTray(DesktopTrayIcon *owner) : TrayBackend(owner), target_([[ANYKEEP_TRAY_OBJC_CLASS alloc] init])
    {
        target_->owner = owner;
        [[UNUserNotificationCenter currentNotificationCenter] setDelegate:target_];
    }

    ~MacTray() override
    {
        clearConnections();
        target_->owner = nullptr;
        [menu_ setDelegate:nil];
        if (item_) {
            [[NSStatusBar systemStatusBar] removeStatusItem:item_];
            [item_ release];
        }
        [menu_ release];
        auto *center = [UNUserNotificationCenter currentNotificationCenter];
        if ([center delegate] == target_)
            [center setDelegate:nil];
        if (target_->notificationId)
            [center removePendingNotificationRequestsWithIdentifiers:@[target_->notificationId]];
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

    bool isMenuTracking() const override { return target_->menuTracking; }

    bool setMenuActions(const QList<QAction *> &actions) override
    {
        if (isMenuTracking())
            return false;
        clearConnections();
        QHash<NSMenuItem *, QPointer<QAction>> replacement;
        NSMenu *menu = [[NSMenu alloc] initWithTitle:@""];
        [menu setAutoenablesItems:NO];
        [menu setDelegate:target_];
        for (auto *action : actions) {
            if (!action) {
                [menu addItem:[NSMenuItem separatorItem]];
                continue;
            }
            NSMenuItem *entry = [[NSMenuItem alloc] initWithTitle:@"" action:@selector(menuAction:) keyEquivalent:@""];
            entry.target = target_;
            replacement.insert(entry, action);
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
        target_->actions = std::move(replacement);
        [menu_ setDelegate:nil];
        if (item_)
            [item_ setMenu:menu];
        [menu_ release];
        menu_ = menu;
        return true;
    }

    void showMessage(const QString &title, const QString &message, bool, int) override
    {
        auto *center = [UNUserNotificationCenter currentNotificationCenter];
        if (target_->notificationId)
            [center removePendingNotificationRequestsWithIdentifiers:@[target_->notificationId]];
        auto *content = [[UNMutableNotificationContent alloc] init];
        content.title = nativeString(title);
        content.body = nativeString(message);
        auto *identifier = [[NSUUID UUID] UUIDString];
        [target_->notificationId release];
        target_->notificationId = [identifier copy];
        auto *request = [UNNotificationRequest requestWithIdentifier:identifier content:content trigger:nil];
        [content release];
        // Request permission on the first actual notification, not on startup.
        // The OS owns the permission decision. If the integration is removed
        // while permission is pending, the request must not be submitted.
        auto *target = target_;
        [center requestAuthorizationWithOptions:UNAuthorizationOptionAlert
                              completionHandler:^(BOOL granted, NSError *error) {
            Q_UNUSED(error)
            if (!granted)
                return;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (target->owner && [target->notificationId isEqualToString:request.identifier])
                    [center addNotificationRequest:request withCompletionHandler:nil];
            });
        }];
    }

private:
    void clearConnections()
    {
        for (const auto &connection : connections_)
            QObject::disconnect(connection);
        connections_.clear();
    }

    ANYKEEP_TRAY_OBJC_CLASS *target_;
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
