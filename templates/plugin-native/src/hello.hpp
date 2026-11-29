#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>

// A QML type of the module of this plugin, empty: add properties, signals and
// slots. The URI of the module is in CMakeLists.txt and in the panel's import.
class Hello : public QObject {
    Q_OBJECT
    QML_ELEMENT

public:
    explicit Hello(QObject* parent = nullptr);
};
