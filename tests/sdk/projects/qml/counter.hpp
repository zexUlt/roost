#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>

// The QML type of the module NativeQml.Fixture: the number of host callbacks
// the library has had, and where its state is.
class Counter : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ Count NOTIFY CountChanged)
    Q_PROPERTY(QString stateAddress READ StateAddress CONSTANT)

public:
    explicit Counter(QObject* parent = nullptr);
    ~Counter() override;

    int Count() const;
    QString StateAddress() const;

signals:
    void CountChanged();
};
