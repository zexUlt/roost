#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>

// A QML type of the module NativeTemplate, empty: add properties, signals and
// slots. QML gets it with `import NativeTemplate`.
class Hello : public QObject {
    Q_OBJECT
    QML_ELEMENT

public:
    explicit Hello(QObject* parent = nullptr);
};
