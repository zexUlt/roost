#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QStringList>
#include <QVariantMap>

// The QML type of the module RoostSessionStats: the number of sessions in each
// state and all of them, as the library counts them, and whether the answer of
// roostd is in and which agents gave none.
class SessionStats : public QObject {
    Q_OBJECT
    QML_ELEMENT
    // The number of sessions of each state present: {"working": 2, "idle": 1}.
    // Until `loaded` it is what the events have told so far.
    Q_PROPERTY(QVariantMap counts READ Counts NOTIFY Changed)
    Q_PROPERTY(int total READ Total NOTIFY Changed)
    // The list of the sessions has been answered (and the connection is not
    // lost since): the counts are of all sessions but those of `unavailable`.
    Q_PROPERTY(bool loaded READ Loaded NOTIFY Changed)
    // The agents that gave no sessions to the last list; theirs are not
    // counted.
    Q_PROPERTY(QStringList unavailable READ Unavailable NOTIFY Changed)

public:
    explicit SessionStats(QObject* parent = nullptr);
    ~SessionStats() override;

    QVariantMap Counts() const;
    int Total() const;
    bool Loaded() const;
    QStringList Unavailable() const;

signals:
    void Changed();
};
