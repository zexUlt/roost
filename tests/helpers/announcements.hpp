#pragma once

#include <QAccessible>
#include <QString>
#include <QStringList>

// The announcements that a window makes to assistive technology while this
// lives: the texts, in order.
class Announcements {
public:
    Announcements() {
        Sink() = &Texts_;
        Previous_ =
            QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
                if (event->type() == QAccessible::Announcement &&
                    Sink() != nullptr) {
                    Sink()->append(
                        static_cast<QAccessibleAnnouncementEvent*>(event)
                            ->message());
                }
            });
    }

    ~Announcements() {
        QAccessible::installUpdateHandler(Previous_);
        Sink() = nullptr;
    }

    Announcements(const Announcements&) = delete;
    Announcements& operator=(const Announcements&) = delete;

    const QStringList& Texts() const { return Texts_; }

private:
    // Where the handler, which is a plain function, puts what it hears.
    static QStringList*& Sink() {
        static QStringList* sink = nullptr;
        return sink;
    }

    QStringList Texts_;
    QAccessible::UpdateHandler Previous_ = nullptr;
};
