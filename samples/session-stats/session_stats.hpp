#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QVariantMap>

// The QML type of the module RoostSessionStats: the number of sessions in each
// state and all of them, as the library counts them.
class SessionStats : public QObject {
    Q_OBJECT
    QML_ELEMENT
    // The number of sessions of each state present: {"working": 2, "idle": 1}.
    Q_PROPERTY(QVariantMap counts READ Counts NOTIFY Changed)
    Q_PROPERTY(int total READ Total NOTIFY Changed)

public:
    explicit SessionStats(QObject* parent = nullptr);
    ~SessionStats() override;

    QVariantMap Counts() const;
    int Total() const;

signals:
    void Changed();
};
