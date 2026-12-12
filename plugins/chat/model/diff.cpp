#include "chat/model/diff.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariantMap>

#include <algorithm>

namespace roost::chat {

namespace {

QVariantMap Line(const char* kind, const QString& text, int oldLine,
                 int newLine) {
    return {{"kind", QString::fromLatin1(kind)},
            {"text", text},
            {"oldLine", oldLine},
            {"newLine", newLine}};
}

// A CRLF text splits on `\n` and leaves the `\r` at the end of each line.
void StripCr(QString& line) {
    if (line.endsWith(u'\r')) {
        line.chop(1);
    }
}

QStringList LinesOf(const QString& text) {
    QStringList lines = text.split(u'\n');
    if (lines.last().isEmpty()) {
        lines.removeLast();
    }
    for (QString& line : lines) {
        StripCr(line);
    }
    return lines;
}

constexpr qsizetype CONTEXT_LINES = 3;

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
    for (QString line : diff.split(u'\n')) {
        StripCr(line);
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

QVariantList DiffOfTexts(const QString& oldText, const QString& newText) {
    const QStringList before = LinesOf(oldText);
    const QStringList after = LinesOf(newText);
    const qsizetype most = std::min(before.size(), after.size());
    qsizetype head = 0;
    while (head < most && before[head] == after[head]) {
        ++head;
    }
    // The same lines but not the same texts: only the end of the last line
    // differs (a final newline or a CR). The last line is shown changed, as
    // there is no other line to carry the difference.
    const bool sameLines = head == before.size() && head == after.size();
    if (sameLines) {
        if (oldText == newText) {
            return {};
        }
        --head;
    }
    qsizetype tail = 0;
    while (!sameLines && tail < most - head &&
           before[before.size() - 1 - tail] == after[after.size() - 1 - tail]) {
        ++tail;
    }
    const qsizetype beforeContext = std::min(head, CONTEXT_LINES);
    const qsizetype afterContext = std::min(tail, CONTEXT_LINES);
    QVariantList lines;
    for (qsizetype i = head - beforeContext; i < head; ++i) {
        lines.append(Line("context", before[i], 0, 0));
    }
    for (qsizetype i = head; i < before.size() - tail; ++i) {
        lines.append(Line("del", before[i], 0, 0));
    }
    for (qsizetype i = head; i < after.size() - tail; ++i) {
        lines.append(Line("add", after[i], 0, 0));
    }
    for (qsizetype i = before.size() - tail;
         i < before.size() - tail + afterContext; ++i) {
        lines.append(Line("context", before[i], 0, 0));
    }
    const qsizetype removed = before.size() - tail - head;
    const qsizetype added = after.size() - tail - head;
    return {
        QVariantMap{{"header", QString()},
                    {"oldStart", 0},
                    {"oldCount", int(beforeContext + removed + afterContext)},
                    {"newStart", 0},
                    {"newCount", int(beforeContext + added + afterContext)},
                    {"lines", lines}}};
}

}  // namespace roost::chat
