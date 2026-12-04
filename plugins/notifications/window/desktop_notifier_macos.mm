#include "notifications/window/desktop_notifier_macos.hpp"

#import <Foundation/Foundation.h>
#import <UserNotifications/UserNotifications.h>

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QStringList>
#include <QUuid>
#include <QtLogging>

#include <deque>
#include <utility>

#include "notifications/window/notification_ids.hpp"

namespace {

// The key of the window's id in the userInfo of a notification.
NSString* const ID_KEY = @"roostId";

QString ToQString(NSString* string) {
    return string == nil ? QString() : QString::fromUtf8(string.UTF8String);
}

NSString* ToNSString(const QString& string) {
    return [NSString stringWithUTF8String:string.toUtf8().constData()];
}

}  // namespace

// Called by the notification center on a thread of its own: it only hands the
// click to the GUI thread (the callback is never given the notifier itself).
@interface RoostNotificationDelegate : NSObject <UNUserNotificationCenterDelegate>
@property(atomic, copy) void (^onActivated)(NSString* identifier, NSString* userInfoId);
@end

@implementation RoostNotificationDelegate

// roost may be the frontmost application: the window controller has already
// decided that this one is shown, so the system must not hide it.
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
       willPresentNotification:(UNNotification*)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completionHandler {
    (void)center;
    (void)notification;
    completionHandler(UNNotificationPresentationOptionBanner |
                      UNNotificationPresentationOptionList);
}

- (void)userNotificationCenter:(UNUserNotificationCenter*)center
    didReceiveNotificationResponse:(UNNotificationResponse*)response
             withCompletionHandler:(void (^)(void))completionHandler {
    (void)center;
    // Read once: the destructor of the notifier may nil it on the GUI thread
    // between a test and a call.
    void (^onActivated)(NSString*, NSString*) = self.onActivated;
    if ([response.actionIdentifier isEqualToString:UNNotificationDefaultActionIdentifier] &&
        onActivated != nil) {
        id roostId = response.notification.request.content.userInfo[ID_KEY];
        onActivated(response.notification.request.identifier,
                    [roostId isKindOfClass:[NSString class]] ? roostId : @"");
    }
    completionHandler();
}

@end

namespace roost::notifications {

namespace {

enum class Authorization { Unknown, Requesting, Granted, Denied };

// How many Shows wait for the answer to the permission request: older ones are
// stale by the time it comes.
constexpr size_t MAX_QUEUED = 3;

struct Pending {
    QString Id;
    QString Title;
    QString Body;
};

}  // namespace

struct MacDesktopNotifier::Impl {
    MacDesktopNotifier* Owner = nullptr;
    bool Bundled = false;
    bool Warned = false;
    NotifierLog Log;
    Authorization State = Authorization::Unknown;
    std::deque<Pending> Queue;
    // Random per process: tells our requests from those of another run or
    // another roost (NotificationIdentifier).
    QString Token = QUuid::createUuid().toString(QUuid::Id128);
    // The identifiers handed to the center, to take them out when we quit.
    QStringList Issued;
    RoostNotificationDelegate* Delegate = nil;

    void Warn(const QString& message) {
        if (!std::exchange(Warned, true)) {
            Log(message);
        }
    }

    // Runs `work` on the GUI thread, if the notifier is still there by then;
    // callable from any thread.
    template <typename Work>
    static void OnGuiThread(QPointer<MacDesktopNotifier> owner, Work work) {
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [owner, work = std::move(work)]() mutable {
                if (owner) {
                    work(*owner);
                }
            },
            Qt::QueuedConnection);
    }

    void Enqueue(Pending item) {
        Queue.push_back(std::move(item));
        while (Queue.size() > MAX_QUEUED) {
            Queue.pop_front();
        }
    }

    void Post(const Pending& item) {
        UNMutableNotificationContent* content = [[UNMutableNotificationContent alloc] init];
        content.title = ToNSString(item.Title);
        content.body = ToNSString(item.Body);
        content.sound = nil;
        content.userInfo = @{ID_KEY : ToNSString(item.Id)};
        const QString identifier = NotificationIdentifier(Token, item.Id);
        if (!Issued.contains(identifier)) {
            Issued.push_back(identifier);
        }
        UNNotificationRequest* request =
            [UNNotificationRequest requestWithIdentifier:ToNSString(identifier)
                                                 content:content
                                                 trigger:nil];
        const QPointer<MacDesktopNotifier> owner(Owner);
        [[UNUserNotificationCenter currentNotificationCenter]
            addNotificationRequest:request
             withCompletionHandler:^(NSError* error) {
               if (error != nil) {
                   const QString text = ToQString(error.localizedDescription);
                   OnGuiThread(owner, [text](MacDesktopNotifier& self) {
                       self.Impl_->Warn(QStringLiteral("no desktop notifications: %1").arg(text));
                   });
               }
             }];
    }

    void Authorize() {
        State = Authorization::Requesting;
        const QPointer<MacDesktopNotifier> owner(Owner);
        [[UNUserNotificationCenter currentNotificationCenter]
            requestAuthorizationWithOptions:UNAuthorizationOptionAlert
                          completionHandler:^(BOOL granted, NSError* error) {
                            const QString text =
                                error != nil ? ToQString(error.localizedDescription) : QString();
                            OnGuiThread(owner, [granted, text](MacDesktopNotifier& self) {
                                self.Impl_->Authorized(granted, text);
                            });
                          }];
    }

    void Authorized(bool granted, const QString& error) {
        if (!granted) {
            State = Authorization::Denied;
            Queue.clear();
            Warn(error.isEmpty() ? QStringLiteral("no desktop notifications: not allowed (System "
                                                  "Settings > Notifications > roost)")
                                 : QStringLiteral("no desktop notifications: %1").arg(error));
            return;
        }
        State = Authorization::Granted;
        for (const Pending& item : std::exchange(Queue, {})) {
            Post(item);
        }
    }
};

MacDesktopNotifier::MacDesktopNotifier(NotifierLog log) : Impl_(std::make_unique<Impl>()) {
    Impl_->Owner = this;
    Impl_->Log = std::move(log);
    // A process with no bundle (build/<preset>/bin/roost) has no identifier,
    // and UNUserNotificationCenter throws for it: it is never asked.
    Impl_->Bundled = [NSBundle mainBundle].bundleIdentifier != nil;
    if (!Impl_->Bundled) {
        return;
    }
    const QPointer<MacDesktopNotifier> owner(this);
    const QString token = Impl_->Token;
    Impl_->Delegate = [[RoostNotificationDelegate alloc] init];
    Impl_->Delegate.onActivated = ^(NSString* identifier, NSString* userInfoId) {
      const auto id = ActivatedNotificationId(ToQString(identifier), ToQString(userInfoId), token);
      if (id) {
          Impl::OnGuiThread(
              owner, [id = *id](MacDesktopNotifier& self) { emit self.Activated(id, QString()); });
      }
    };
    [UNUserNotificationCenter currentNotificationCenter].delegate = Impl_->Delegate;
}

MacDesktopNotifier::~MacDesktopNotifier() {
    if (Impl_->Bundled) {
        // The center holds its delegate weakly; the callback must not outlive
        // the notifier all the same.
        Impl_->Delegate.onActivated = nil;
        // Nobody is left to hear a click: take our notifications away.
        NSMutableArray<NSString*>* issued = [NSMutableArray array];
        for (const QString& identifier : std::as_const(Impl_->Issued)) {
            [issued addObject:ToNSString(identifier)];
        }
        if (issued.count > 0) {
            UNUserNotificationCenter* center = [UNUserNotificationCenter currentNotificationCenter];
            [center removeDeliveredNotificationsWithIdentifiers:issued];
            [center removePendingNotificationRequestsWithIdentifiers:issued];
        }
    }
}

void MacDesktopNotifier::Show(const QString& id, const QString& title, const QString& body) {
    if (!Impl_->Bundled) {
        Impl_->Warn(QStringLiteral("desktop notifications need roost.app"));
        return;
    }
    switch (Impl_->State) {
        case Authorization::Denied:
            return;
        case Authorization::Granted:
            Impl_->Post({id, title, body});
            return;
        case Authorization::Unknown:
            Impl_->Enqueue({id, title, body});
            Impl_->Authorize();
            return;
        case Authorization::Requesting:
            Impl_->Enqueue({id, title, body});
            return;
    }
}

}  // namespace roost::notifications
