#include "artifact_files.hpp"

#include <QFile>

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

}  // namespace roost::artifacts
