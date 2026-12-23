#pragma once

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QString>
#include <QVariantMap>

namespace roost::artifacts {

// The text of a file for the panel artifacts.view: the window reads the file
// itself (QML cannot: XMLHttpRequest refuses local files).
class ArtifactFiles : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    explicit ArtifactFiles(QObject* parent = nullptr) : QObject(parent) {}

    // The first `maxBytes` bytes of the file as UTF-8 text:
    // {text, truncated: more is in the file, error: "" or why it is not read}.
    Q_INVOKABLE QVariantMap readText(const QString& path, int maxBytes) const;

    // The file that a relative link of a document in `folder` names: percents
    // decoded, `?` and `#` dropped, symbolic links followed to the file they
    // end at. "" for a scheme, `//host`, an absolute path or no regular file.
    Q_INVOKABLE QString linkedFile(const QString& folder,
                                   const QString& link) const;

    // The path with symlinks resolved (the backend sends such paths), the
    // path itself when it does not exist.
    Q_INVOKABLE QString canonicalPath(const QString& path) const;

    // The home directory, resolved the same way.
    Q_INVOKABLE QString homePath() const;
};

}  // namespace roost::artifacts
