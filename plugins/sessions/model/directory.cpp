#include "sessions/model/directory.hpp"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>

namespace roost::sessions {

namespace {

// `home` itself or a path under it, as a prefix of `path` that ends at a
// separator or at the end of the path.
bool IsUnder(const QString& path, const QString& home) {
    return path.startsWith(home) &&
           (path.size() == home.size() || path.at(home.size()) == u'/');
}

QString Expanded(const QString& path) {
    if (path == u'~' || path.startsWith(QStringLiteral("~/"))) {
        return QDir::homePath() + path.mid(1);
    }
    return path;
}

}  // namespace

DirectoryCheck CheckDirectory(const QString& typed) {
    if (typed.trimmed().isEmpty()) {
        return {typed.trimmed(), QStringLiteral("No directory")};
    }
    // The text as typed wins when it names an existing path, so that a
    // directory whose name ends with a blank (a session's cwd) is usable.
    QString path = Expanded(typed);
    if (!QFileInfo::exists(path)) {
        path = Expanded(typed.trimmed());
    }
    if (!QDir::isAbsolutePath(path)) {
        return {path, path + QStringLiteral(" is not an absolute path")};
    }
    const QFileInfo info(path);
    if (!info.exists()) {
        return {path, path + QStringLiteral(" does not exist")};
    }
    if (!info.isDir()) {
        return {path, path + QStringLiteral(" is not a directory")};
    }
    if (!info.isReadable()) {
        return {path, path + QStringLiteral(" cannot be read")};
    }
    if (!info.isExecutable()) {
        return {path, path + QStringLiteral(" cannot be entered")};
    }
    return {path, {}};
}

DirectoryCompletion CompleteDirectory(const QString& typed) {
    DirectoryCompletion out;
    out.Text = typed;
    const qsizetype slash = typed.lastIndexOf(u'/');
    if (typed == u'~') {
        out.Text = QStringLiteral("~/");
        return out;
    }
    if (slash < 0) {
        return out;
    }
    const QString base = typed.left(slash + 1);
    const QString component = typed.mid(slash + 1);
    const QString directory = Expanded(base);
    if (!QDir::isAbsolutePath(directory)) {
        return out;
    }
    const bool hidden = component.startsWith(u'.');
    // Every entry counts against the cap, files too; only a directory (a
    // symlink to one as well) with a matching name is a candidate.
    QDirIterator it(directory, QDir::AllEntries | QDir::NoDotAndDotDot |
                                   QDir::Hidden | QDir::System);
    int scanned = 0;
    while (it.hasNext()) {
        if (++scanned > MAX_SCANNED_ENTRIES) {
            out.Truncated = true;
            break;
        }
        it.next();
        const QString name = it.fileName();
        if (name.startsWith(component, Qt::CaseSensitive) &&
            (hidden || !name.startsWith(u'.')) && it.fileInfo().isDir()) {
            out.Candidates.append(name);
        }
    }
    out.Candidates.sort();
    if (out.Candidates.isEmpty()) {
        return out;
    }
    QString common = out.Candidates.first();
    for (const QString& name : std::as_const(out.Candidates)) {
        qsizetype same = 0;
        while (same < common.size() && same < name.size() &&
               common.at(same) == name.at(same)) {
            ++same;
        }
        common.truncate(same);
    }
    if (out.Candidates.size() == 1 && common != component) {
        common += u'/';
    }
    if (common.size() > component.size()) {
        out.Text = base + common;
    }
    return out;
}

QString ShownDirectory(const QString& path) {
    const QString home = QDir::homePath();
    if (home.size() > 1 && IsUnder(path, home)) {
        return QStringLiteral("~") + path.mid(home.size());
    }
    return path;
}

}  // namespace roost::sessions
