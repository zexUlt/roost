#include "artifact_files.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUrl>

namespace roost::artifacts {

QVariantMap ArtifactFiles::readText(const QString& path, int maxBytes) const {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {{"text", QString()},
                {"truncated", false},
                {"error", file.errorString()}};
    }
    // One byte more than asked tells that the file goes on.
    QByteArray bytes = file.read(qint64{maxBytes} + 1);
    const bool truncated = bytes.size() > maxBytes;
    bytes.truncate(maxBytes);
    return {{"text", QString::fromUtf8(bytes)},
            {"truncated", truncated},
            {"error", QString()}};
}

QString ArtifactFiles::linkedFile(const QString& folder,
                                  const QString& link) const {
    const QUrl url(link);
    if (folder.isEmpty() || !url.scheme().isEmpty() ||
        !url.authority().isEmpty() || url.path().startsWith('/')) {
        return {};
    }
    const QFileInfo file(
        QUrl::fromLocalFile(folder + '/').resolved(url).toLocalFile());
    return file.isFile() ? file.canonicalFilePath() : QString();
}

QString ArtifactFiles::canonicalPath(const QString& path) const {
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? path : canonical;
}

QString ArtifactFiles::homePath() const {
    return canonicalPath(QDir::homePath());
}

}  // namespace roost::artifacts
