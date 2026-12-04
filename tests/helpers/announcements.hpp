// What a window tells the assistive technology while this object lives: the
// texts of `Accessible.announce`, in order, with the priority of each. The
// update handler of QAccessible gets the event whether or not a screen reader
// runs, so a test hears what a reader would. One at a time: the handler is a
// plain function and writes where the newest object points.

#pragma once

#include <QAccessible>
#include <QString>
#include <QStringList>

#include <vector>

namespace roost::testing {

class Announcements {
public:
    Announcements() {
        Sink() = this;
        Previous_ =
            QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
                if (event->type() == QAccessible::Announcement &&
                    Sink() != nullptr) {
                    const auto* announcement =
                        static_cast<QAccessibleAnnouncementEvent*>(event);
                    Sink()->Texts_.append(announcement->message());
                    Sink()->Politeness_.push_back(announcement->politeness());
                }
            });
    }

    ~Announcements() {
        QAccessible::installUpdateHandler(Previous_);
        Sink() = nullptr;
    }

    Announcements(const Announcements&) = delete;
    Announcements& operator=(const Announcements&) = delete;

    // What was announced, in order.
    const QStringList& Texts() const { return Texts_; }

    // How it was announced: the priority of the first announcement of `text`,
    // or Polite if there is none (check Texts() first).
    QAccessible::AnnouncementPoliteness PolitenessOf(
        const QString& text) const {
        const qsizetype at = Texts_.indexOf(text);
        return at < 0 ? QAccessible::AnnouncementPoliteness::Polite
                      : Politeness_[static_cast<size_t>(at)];
    }

    // How many times `text` was announced.
    qsizetype CountOf(const QString& text) const { return Texts_.count(text); }

private:
    static Announcements*& Sink() {
        static Announcements* sink = nullptr;
        return sink;
    }

    QStringList Texts_;
    std::vector<QAccessible::AnnouncementPoliteness> Politeness_;
    QAccessible::UpdateHandler Previous_ = nullptr;
};

}  // namespace roost::testing
