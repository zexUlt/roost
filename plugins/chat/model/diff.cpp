#include "chat/model/diff.hpp"

#include <QRegularExpression>
#include <QVariantMap>

namespace roost::chat {

namespace {

QVariantMap Line(const char* kind, const QString& text, int oldLine,
                 int newLine) {
    return {{"kind", QString::fromLatin1(kind)},
            {"text", text},
            {"oldLine", oldLine},
            {"newLine", newLine}};
}

}  // namespace

QVariantList ParseUnifiedDiff(const QString& diff) {
    static const QRegularExpression HEADER(
        QStringLiteral(R"(^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@)"));
    QVariantList hunks;
    QVariantMap hunk;
    QVariantList lines;
    int oldLeft = 0;
    int newLeft = 0;
    int oldLine = 0;
    int newLine = 0;
    const auto close = [&] {
        if (!hunk.isEmpty()) {
            hunk["lines"] = lines;
            hunks.append(hunk);
            hunk.clear();
            lines.clear();
        }
    };
    for (const QString& line : diff.split(u'\n')) {
        if (oldLeft > 0 || newLeft > 0) {
            const QChar sign = line.isEmpty() ? u' ' : line.at(0);
            const QString text = line.mid(1);
            if (sign == u'+' && newLeft > 0) {
                lines.append(Line("add", text, 0, newLine++));
                --newLeft;
                continue;
            }
            if (sign == u'-' && oldLeft > 0) {
                lines.append(Line("del", text, oldLine++, 0));
                --oldLeft;
                continue;
            }
            if (sign == u' ' && oldLeft > 0 && newLeft > 0) {
                lines.append(Line("context", text, oldLine++, newLine++));
                --oldLeft;
                --newLeft;
                continue;
            }
        }
        const auto match = HEADER.match(line);
        if (!match.hasMatch()) {
            continue;
        }
        close();
        // A count that is left out means 1.
        const auto count = [&](int group) {
            return match.capturedLength(group) == 0
                       ? 1
                       : match.captured(group).toInt();
        };
        oldLine = match.captured(1).toInt();
        newLine = match.captured(3).toInt();
        oldLeft = count(2);
        newLeft = count(4);
        hunk = {{"header", line},
                {"oldStart", oldLine},
                {"oldCount", oldLeft},
                {"newStart", newLine},
                {"newCount", newLeft}};
    }
    close();
    return hunks;
}

}  // namespace roost::chat
