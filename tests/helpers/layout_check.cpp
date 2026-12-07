#include "helpers/layout_check.hpp"

#include <QDeadlineTimer>
#include <QQuickItem>
#include <QRectF>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <functional>

#include "helpers/snapshot.hpp"

namespace roost::testing {

namespace {

constexpr double TOLERANCE = 0.5;
constexpr int NO_WRAP = 0;  // QQuickText::NoWrap
constexpr int NAMED_ANCESTORS = 2;
constexpr int SNIPPET = 32;
constexpr int FRAME_MS = 10000;

// What the walk carries down: the clipping ancestors, nearest last.
struct Down {
    QList<const QQuickItem*> Clips;
};

bool Is(const QQuickItem* item, const char* type) {
    return item->inherits(type);
}

bool IsText(const QQuickItem* item) { return Is(item, "QQuickText"); }

QString TextOf(const QQuickItem* item) {
    return item->property("text").toString();
}

bool HasContent(const QQuickItem* item) {
    if (IsText(item)) {
        return !TextOf(item).isEmpty();
    }
    if (Is(item, "QQuickTextInput") || Is(item, "QQuickTextEdit")) {
        return true;
    }
    if (Is(item, "QQuickImage")) {
        return !item->property("source").toUrl().isEmpty();
    }
    return Is(item, "QQuickControl") && !Is(item, "QQuickPane") &&
           !Is(item, "QQuickScrollBar");
}

QString TypeName(const QQuickItem* item) {
    static const QRegularExpression QML_SUFFIX(QStringLiteral("_QML.*$"));
    QString name = QString::fromLatin1(item->metaObject()->className());
    name.remove(QML_SUFFIX);
    if (name.startsWith(QLatin1String("QQuick"))) {
        name.remove(0, 6);
    }
    return name;
}

QString Own(const QQuickItem* item) {
    if (!item->objectName().isEmpty()) {
        return item->objectName();
    }
    const QQuickItem* const parent = item->parentItem();
    const qsizetype index =
        parent != nullptr ? parent->childItems().indexOf(item) : 0;
    return QStringLiteral("%1[%2]").arg(TypeName(item)).arg(index);
}

// The item and the two nearest ancestors with a name, and a piece of the text.
QString Path(const QQuickItem* item) {
    QStringList parts{Own(item)};
    int named = 0;
    for (const QQuickItem* up = item->parentItem();
         up != nullptr && named < NAMED_ANCESTORS; up = up->parentItem()) {
        if (!up->objectName().isEmpty()) {
            parts.prepend(up->objectName());
            ++named;
        }
    }
    QString path = parts.join(u'/');
    if (IsText(item) && !TextOf(item).isEmpty()) {
        QString text = TextOf(item).simplified();
        if (text.size() > SNIPPET) {
            text = text.left(SNIPPET) + QStringLiteral("...");
        }
        path += QStringLiteral(" \"%1\"").arg(text);
    }
    return path;
}

bool Allowed(const QQuickItem* item, const QStringList& allow) {
    for (const QQuickItem* up = item; up != nullptr; up = up->parentItem()) {
        if (!up->objectName().isEmpty() && allow.contains(up->objectName())) {
            return true;
        }
    }
    return false;
}

QRectF Scene(const QQuickItem* item) {
    return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
}

QString Num(double value) { return QString::number(value, 'f', 1); }

QString Box(const QRectF& rect) {
    return QStringLiteral("[x=%1 y=%2 %3x%4]")
        .arg(Num(rect.x()), Num(rect.y()), Num(rect.width()),
             Num(rect.height()));
}

bool Visible(const QQuickItem* item) {
    return item->isVisible() && item->opacity() > 0;
}

// The visible items of the tree, each before the items below it.
void Walk(QQuickItem* item, const std::function<void(QQuickItem*)>& visit) {
    if (!Visible(item)) {
        return;
    }
    visit(item);
    for (QQuickItem* const child : item->childItems()) {
        Walk(child, visit);
    }
}

// How much of the line there is: the characters of the longest line of the
// text, which its one-line width is for.
int LongestLine(const QString& text) {
    int longest = 1;
    for (const QString& line : text.split(u'\n')) {
        longest = std::max(longest, static_cast<int>(line.size()));
    }
    return longest;
}

class Checker {
public:
    Checker(QQuickWindow* window, const QStringList& allow)
        : Allow_(allow),
          Content_(0, 0, window->contentItem()->width(),
                   window->contentItem()->height()) {}

    void Check(QQuickItem* item, const Down& down) {
        if (!Visible(item)) {
            return;
        }
        if (!Allowed(item, Allow_)) {
            CheckItem(item, down);
        }
        Down next = down;
        if (item->clip()) {
            next.Clips.append(item);
        }
        for (QQuickItem* const child : item->childItems()) {
            Check(child, next);
        }
        if (Is(item, "QQuickLayout") || Is(item, "QQuickBasePositioner")) {
            CheckOverlaps(item);
        }
    }

    QStringList Problems() const { return Problems_; }

private:
    void Add(const char* kind, const QQuickItem* item, const QString& what) {
        Problems_.append(QStringLiteral("%1: %2: %3")
                             .arg(QLatin1String(kind), Path(item), what));
    }

    void CheckItem(QQuickItem* item, const Down& down) {
        const bool content = HasContent(item);
        if (IsText(item) && !TextOf(item).isEmpty()) {
            CheckText(item);
        }
        if (!content) {
            return;
        }
        if (item->width() <= 0 || item->height() <= 0) {
            Add("zero-size", item,
                QStringLiteral("%1x%2").arg(Num(item->width()),
                                            Num(item->height())));
            return;
        }
        CheckBounds(item, down);
    }

    void CheckText(QQuickItem* item) {
        if (item->width() <= 0) {
            return;
        }
        const double width = item->width();
        const double contentWidth = item->property("contentWidth").toDouble();
        const int wrap = item->property("wrapMode").toInt();
        const int lines = item->property("lineCount").toInt();
        if (item->property("truncated").toBool()) {
            Add("truncated", item,
                QStringLiteral("width %1, the text needs %2")
                    .arg(Num(width), Num(item->implicitWidth())));
        }
        if (wrap == NO_WRAP && contentWidth > width + TOLERANCE) {
            Add("too-wide", item,
                QStringLiteral("contentWidth %1 > width %2")
                    .arg(Num(contentWidth), Num(width)));
        }
        if (wrap != NO_WRAP && lines > 1) {
            const QString text = TextOf(item);
            const double glyph = item->implicitWidth() / LongestLine(text);
            const double perLine = width / glyph;
            const bool shortLabel = !text.contains(u'\n') &&
                                    item->implicitWidth() <= SHORT_LABEL_PX;
            if (glyph > 0 && (perLine < SQUEEZED_CHARS || shortLabel)) {
                Add("squeezed", item,
                    QStringLiteral(
                        "width %1 for %2 lines, about %3 characters in a "
                        "line (one line needs %4)")
                        .arg(Num(width))
                        .arg(lines)
                        .arg(Num(perLine), Num(item->implicitWidth())));
            }
        }
    }

    void CheckBounds(QQuickItem* item, const Down& down) {
        const QRectF scene = Scene(item);
        if (down.Clips.isEmpty()) {
            if (scene.left() < Content_.left() - TOLERANCE ||
                scene.top() < Content_.top() - TOLERANCE ||
                scene.right() > Content_.right() + TOLERANCE ||
                scene.bottom() > Content_.bottom() + TOLERANCE) {
                Add("outside", item,
                    QStringLiteral("%1 in the window %2x%3")
                        .arg(Box(scene), Num(Content_.width()),
                             Num(Content_.height())));
            }
            return;
        }
        // From the nearest clip outwards: what a Flickable scrolls along an
        // axis is not hidden by it, nor by anything outside it on that axis.
        constexpr double far = 1e9;
        bool scrollsY = false;
        bool scrollsX = false;
        const auto limit = [&](QRectF rect) {
            if (scrollsY) {
                rect.setTop(-far);
                rect.setBottom(far);
            }
            if (scrollsX) {
                rect.setLeft(-far);
                rect.setRight(far);
            }
            return rect;
        };
        QRectF clips = QRectF(-far, -far, 2 * far, 2 * far);
        for (auto it = down.Clips.crbegin(); it != down.Clips.crend(); ++it) {
            const QQuickItem* const clip = *it;
            if (Is(clip, "QQuickFlickable")) {
                scrollsY =
                    scrollsY || clip->property("contentHeight").toDouble() >
                                    clip->height() + TOLERANCE;
                scrollsX =
                    scrollsX || clip->property("contentWidth").toDouble() >
                                    clip->width() + TOLERANCE;
            }
            clips = clips.intersected(limit(Scene(clip)));
        }
        const QRectF shown = limit(Content_).intersected(clips);
        if (!shown.intersects(scene)) {
            Add("outside", item,
                QStringLiteral("%1 is wholly outside what its clipping "
                               "ancestors show %2")
                    .arg(Box(scene), Box(shown)));
        }
    }

    void CheckOverlaps(QQuickItem* parent) {
        QList<QQuickItem*> shown;
        for (QQuickItem* const child : parent->childItems()) {
            if (Visible(child) && child->width() > 0 && child->height() > 0) {
                shown.append(child);
            }
        }
        for (qsizetype first = 0; first < shown.size(); ++first) {
            for (qsizetype second = first + 1; second < shown.size();
                 ++second) {
                QQuickItem* const a = shown[first];
                QQuickItem* const b = shown[second];
                if (Allowed(a, Allow_) || Allowed(b, Allow_)) {
                    continue;
                }
                const QRectF cross = Scene(a).intersected(Scene(b));
                if (cross.width() > TOLERANCE && cross.height() > TOLERANCE) {
                    Problems_.append(
                        QStringLiteral("overlap: %1 and %2: cross by %3x%4")
                            .arg(Path(a), Path(b), Num(cross.width()),
                                 Num(cross.height())));
                }
            }
        }
    }

    QStringList Allow_;
    QRectF Content_;
    QStringList Problems_;
};

// The geometry of the visible items, to tell that it has settled.
QString Geometry(QQuickWindow* window) {
    QString signature;
    Walk(window->contentItem(), [&signature](QQuickItem* item) {
        const QRectF scene = Scene(item);
        signature += QStringLiteral("%1,%2,%3,%4;")
                         .arg(Num(scene.x()), Num(scene.y()),
                              Num(scene.width()), Num(scene.height()));
        if (IsText(item)) {
            signature +=
                QStringLiteral("%1,%2;")
                    .arg(item->property("lineCount").toInt())
                    .arg(Num(item->property("contentWidth").toDouble()));
        }
    });
    return signature;
}

}  // namespace

QStringList LayoutProblems(QQuickWindow* window, const QStringList& allow) {
    Checker checker(window, allow);
    checker.Check(window->contentItem(), {});
    return checker.Problems();
}

bool WaitForLayout(QQuickWindow* window, int timeoutMs) {
    constexpr int stableFrames = 2;
    QSignalSpy swapped(window, &QQuickWindow::frameSwapped);
    QDeadlineTimer deadline(timeoutMs);
    QString previous;
    int stable = 0;
    while (!deadline.hasExpired()) {
        swapped.clear();
        window->update();
        if (!swapped.wait(static_cast<int>(
                std::max<qint64>(1, deadline.remainingTime())))) {
            return false;
        }
        const QString now = Geometry(window);
        stable = now == previous ? stable + 1 : 0;
        previous = now;
        if (stable >= stableFrames) {
            return true;
        }
    }
    return false;
}

QList<int> SweepWidths(const QQuickWindow* window) {
    QList<int> widths{window->minimumWidth(), window->width(),
                      2 * window->width()};
    std::ranges::sort(widths);
    widths.erase(std::ranges::unique(widths).begin(), widths.end());
    return widths;
}

QStringList SweepProblems(QQuickWindow* window, const QStringList& allow,
                          const QList<int>& widths) {
    const QString name = window->objectName().isEmpty()
                             ? QStringLiteral("window")
                             : window->objectName();
    const int original = window->width();
    QList<int> sizes = widths.isEmpty() ? SweepWidths(window) : widths;
    std::ranges::sort(sizes);
    sizes.erase(std::ranges::unique(sizes).begin(), sizes.end());
    QStringList all;
    for (const int width : sizes) {
        const QString tag = QStringLiteral("%1 w=%2").arg(name).arg(width);
        window->setWidth(width);
        if (!QTest::qWaitFor([&] { return window->width() == width; },
                             FRAME_MS)) {
            all.append(QStringLiteral("%1: the window did not take the width, "
                                      "it has %2")
                           .arg(tag)
                           .arg(window->width()));
            continue;
        }
        if (!WaitForLayout(window)) {
            all.append(
                QStringLiteral("%1: the layout did not settle").arg(tag));
            continue;
        }
        const QStringList found = LayoutProblems(window, allow);
        for (const QString& line : found) {
            all.append(tag + QStringLiteral(": ") + line);
        }
        if (!found.isEmpty()) {
            SaveSnapshot(window, QStringLiteral("%1-w%2").arg(name).arg(width));
        }
    }
    window->setWidth(original);
    if (!QTest::qWaitFor([&] { return window->width() == original; },
                         FRAME_MS)) {
        all.append(QStringLiteral("%1: the window did not take its width back")
                       .arg(name));
    }
    return all;
}

}  // namespace roost::testing
