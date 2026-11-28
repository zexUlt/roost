// A DesktopNotifier for the tests of the window's notifications: it records
// what it is asked to show, in place of the operating system, and Click is the
// click of the user on one of them (with the activation token of the click, if
// the system gave one).

#pragma once

#include <QString>

#include <vector>

#include "notifications/window/desktop_notifier.hpp"

namespace roost::testing {

// What a notification was asked to show.
struct Shown {
    QString Id;
    QString Title;
    QString Body;
    bool operator==(const Shown&) const = default;
};

class RecordingNotifier : public notifications::DesktopNotifier {
public:
    void Show(const QString& id, const QString& title,
              const QString& body) override {
        Calls.push_back({id, title, body});
    }

    void Click(const QString& id, const QString& activationToken = {}) {
        emit Activated(id, activationToken);
    }

    std::vector<Shown> Calls;
};

}  // namespace roost::testing
