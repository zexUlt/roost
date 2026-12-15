#include "helpers/layout_check.hpp"

#include <QDeadlineTimer>
#include <QFont>
#include <QFontMetricsF>
#include <QPointer>
#include <QQuickItem>
#include <QRectF>
#include <QRegularExpression>
#include <QScreen>
#include <QSignalSpy>
#include <QTest>
#include <QTextDocument>

#include <algorithm>
#include <cmath>
#include <functional>

#include "helpers/snapshot.hpp"

namespace roost::testing {

namespace {

constexpr double TOLERANCE = 0.5;
constexpr int NO_WRAP = 0;  // QQuickText::NoWrap
// QQuickText::PlainText and AutoText are Qt::PlainText and Qt::AutoText.
constexpr int PLAIN_TEXT = Qt::PlainText;
constexpr int AUTO_TEXT = Qt::AutoText;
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

// The objectNames of the item and of everything above it.
QStringList NamesOf(const QQuickItem* item) {
    QStringList names;
    for (const QQuickItem* up = item; up != nullptr; up = up->parentItem()) {
        if (!up->objectName().isEmpty()) {
            names.append(up->objectName());
        }
    }
    return names;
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

// Whether the text is shown as it is written: no markup to take for text.
bool IsPlain(const QQuickItem* item) {
    const int format = item->property("textFormat").toInt();
    if (format == PLAIN_TEXT) {
        return true;
    }
    return format == AUTO_TEXT && !Qt::mightBeRichText(TextOf(item));
}

// The width of the widest word of the text, in the font of the item.
double WidestWord(const QQuickItem* item) {
    static const QRegularExpression SPACE(QStringLiteral(R"(\s+)"));
    const QFontMetricsF metrics(item->property("font").value<QFont>());
    double widest = 0;
    for (const QString& word : TextOf(item).split(SPACE, Qt::SkipEmptyParts)) {
        widest = std::max(widest, metrics.horizontalAdvance(word));
    }
    return widest;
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

    QList<LayoutProblem> Problems() const { return Problems_; }

private:
    void Add(const char* kind, const QQuickItem* item, const QString& what,
             const QRectF& shown = {}) {
        Problems_.append(
            {.Kind = QLatin1String(kind),
             .Names = NamesOf(item),
             .Window = {},
             .Line = QStringLiteral("%1: %2: %3")
                         .arg(QLatin1String(kind), Path(item), what),
             .Own = item->objectName(),
             .Text = IsText(item) ? TextOf(item) : QString(),
             .Box = Scene(item),
             .Shown = shown,
             .Size = QSizeF(item->width(), item->height())});
    }

    void CheckItem(QQuickItem* item, const Down& down) {
        const bool content = HasContent(item);
        if (Is(item, "QQuickScrollBar")) {
            const bool vertical =
                item->property("orientation").toInt() == Qt::Vertical;
            const double length = vertical ? item->height() : item->width();
            const double thickness = vertical ? item->width() : item->height();
            if (length <= thickness) {
                Add("scroll-bar", item,
                    QStringLiteral("%1x%2: no longer than it is thick, the "
                                   "bar was not laid out")
                        .arg(Num(item->width()), Num(item->height())));
            }
        }
        if (IsText(item) && !TextOf(item).isEmpty()) {
            CheckText(item);
        }
        if (!content) {
            // A Flickable has no content of its own, but it is the box of what
            // it scrolls: it has to be in the window and in the clips above it.
            if (Is(item, "QQuickFlickable") && item->width() > 0 &&
                item->height() > 0) {
                CheckBounds(item, down);
            }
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

    // An elided text is fine when an owner above it says the whole of it in
    // a tooltip (21-ui.md: ElideRight with the full text in a tooltip).
    bool HasTooltipOfItsText(QQuickItem* item) {
        for (QQuickItem* up = item; up != nullptr; up = up->parentItem()) {
            for (QObject* child : up->children()) {
                if (QByteArray(child->metaObject()->className()) ==
                        "QQuickToolTipAttached" &&
                    child->property("text").toString() == TextOf(item)) {
                    return true;
                }
            }
        }
        return false;
    }

    void CheckText(QQuickItem* item) {
        if (item->width() <= 0) {
            return;
        }
        const double width = item->width();
        const double contentWidth = item->property("contentWidth").toDouble();
        const int wrap = item->property("wrapMode").toInt();
        const int lines = item->property("lineCount").toInt();
        if (item->property("truncated").toBool() &&
            !HasTooltipOfItsText(item)) {
            Add("truncated", item,
                QStringLiteral("width %1, the text needs %2")
                    .arg(Num(width), Num(item->implicitWidth())));
        }
        if (wrap == NO_WRAP && contentWidth > width + TOLERANCE) {
            Add("too-wide", item,
                QStringLiteral("contentWidth %1 > width %2")
                    .arg(Num(contentWidth), Num(width)));
        }
        if (wrap == NO_WRAP || !IsPlain(item)) {
            return;
        }
        const double room = width - item->property("leftPadding").toDouble() -
                            item->property("rightPadding").toDouble();
        const double word = WidestWord(item);
        if (word > room + TOLERANCE) {
            Add("squeezed", item,
                QStringLiteral("width %1, the widest word needs %2")
                    .arg(Num(room), Num(word)));
        }
        if (lines > 1) {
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
        // From the nearest clip outwards: what a Flickable scrolls along an
        // axis is not hidden by it, nor by anything outside it on that axis.
        // The box of the Flickable itself is checked as an item of its own, so
        // the lift is for what it holds.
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
        if (scene.left() < shown.left() - TOLERANCE ||
            scene.top() < shown.top() - TOLERANCE ||
            scene.right() > shown.right() + TOLERANCE ||
            scene.bottom() > shown.bottom() + TOLERANCE) {
            Add("outside", item,
                QStringLiteral("%1 is not within what the window and its "
                               "clipping ancestors show %2")
                    .arg(Box(scene), Box(shown)),
                shown);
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
                        {.Kind = QStringLiteral("overlap"),
                         .Names = NamesOf(a) + NamesOf(b),
                         .Window = {},
                         .Line = QStringLiteral(
                                     "overlap: %1 and %2: cross by %3x%4")
                                     .arg(Path(a), Path(b), Num(cross.width()),
                                          Num(cross.height())),
                         .Own = a->objectName(),
                         .Box = Scene(a).united(Scene(b))});
                }
            }
        }
    }

    QStringList Allow_;
    QRectF Content_;
    QList<LayoutProblem> Problems_;
};

// The geometry of the visible items, to tell that it has settled, with the
// least size of the window: it can be bound to the layout and come after the
// items.
QString Geometry(QQuickWindow* window) {
    QString signature = QStringLiteral("%1x%2;")
                            .arg(window->minimumWidth())
                            .arg(window->minimumHeight());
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

// The box of an item as the layout of the window gives it, for the comparison
// of a layout with itself later. In the scene, but for what a Flickable holds:
// that in the frame of its content, where it is scrolled being state, not
// layout.
QRectF LayoutBox(const QQuickItem* item) {
    const QRectF own(0, 0, item->width(), item->height());
    for (const QQuickItem* up = item; up->parentItem() != nullptr;
         up = up->parentItem()) {
        const QQuickItem* const parent = up->parentItem();
        if (Is(parent, "QQuickFlickable") &&
            parent->property("contentItem").value<QQuickItem*>() == up) {
            return item->mapRectToItem(up, own);
        }
    }
    return item->mapRectToScene(own);
}

bool IsScrollState(const QQuickItem* item) {
    const QQuickItem* const parent = item->parentItem();
    return Is(item, "QQuickScrollBar") ||
           (parent != nullptr && Is(parent, "QQuickFlickable") &&
            parent->property("contentItem").value<QQuickItem*>() == item);
}

// The items that a layout is compared by: the visible ones that are layout, and
// not state, with the box each has.
struct Placed {
    QPointer<QQuickItem> Item;
    QRectF Box;
};

QList<Placed> PlaceItems(QQuickItem* top, const QStringList& allow) {
    QList<Placed> placed;
    std::function<void(QQuickItem*)> visit = [&](QQuickItem* item) {
        if (!Visible(item) || IsScrollState(item)) {
            return;
        }
        if (!Allowed(item, allow)) {
            placed.append({.Item = item, .Box = LayoutBox(item)});
        }
        for (QQuickItem* const child : item->childItems()) {
            visit(child);
        }
    };
    visit(top);
    return placed;
}

bool SameBox(const QRectF& a, const QRectF& b) {
    return std::abs(a.x() - b.x()) <= TOLERANCE &&
           std::abs(a.y() - b.y()) <= TOLERANCE &&
           std::abs(a.width() - b.width()) <= TOLERANCE &&
           std::abs(a.height() - b.height()) <= TOLERANCE;
}

}  // namespace

QList<LayoutProblem> LayoutProblems(QQuickWindow* window,
                                    const QStringList& allow,
                                    QQuickItem* scope) {
    Checker checker(window, allow);
    checker.Check(scope != nullptr ? scope : window->contentItem(), {});
    QList<LayoutProblem> problems = checker.Problems();
    if (scope != nullptr) {
        for (LayoutProblem& problem : problems) {
            problem.Scope = Scene(scope);
        }
    }
    return problems;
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

QList<int> SweepWidths(const QQuickWindow* window, int between) {
    // Twice the width, but not more than the screen has to give or the window
    // allows: a window cannot take a width it is refused, and a sweep that
    // asked for it would fail for that and not for the layout.
    int widest = 2 * window->width();
    if (const QScreen* const screen = window->screen()) {
        widest = std::min(widest, screen->availableGeometry().width());
    }
    widest = std::min(widest, window->maximumWidth());
    widest = std::max(widest, window->width());
    QList<int> widths{window->minimumWidth(), window->width(), widest};
    const int least = std::min(window->minimumWidth(), window->width());
    for (int point = 1; point <= between; ++point) {
        widths.append(least +
                      (window->width() - least) * point / (between + 1));
    }
    std::ranges::sort(widths);
    widths.erase(std::ranges::unique(widths).begin(), widths.end());
    return widths;
}

QList<LayoutProblem> SweepProblems(QQuickWindow* window,
                                   const QStringList& allow,
                                   const QList<int>& widths, QQuickItem* scope,
                                   const QString& scopeName,
                                   const SweepOptions& options) {
    QString name = window->objectName().isEmpty() ? QStringLiteral("window")
                                                  : window->objectName();
    if (scope != nullptr) {
        const QString scoped =
            scopeName.isEmpty() ? scope->objectName() : scopeName;
        if (!scoped.isEmpty()) {
            name += u'+' + scoped;
        }
    }
    // The layout settles first: the least size of a window can be bound to its
    // layout (`minimumHeight: column.Layout.minimumHeight`), which is updated
    // on a polish; read before it, it is an old one, and the window is swept
    // below the least size it has.
    const bool compare = WaitForLayout(window);
    const QSize original = window->size();
    QList<int> sizes = widths.isEmpty() ? SweepWidths(window) : widths;
    std::ranges::sort(sizes);
    sizes.erase(std::ranges::unique(sizes).begin(), sizes.end());
    // The sizes: each width at the height the window has, then, when the window
    // has a least height, the least width and the one it has at that height.
    QList<QSize> asked;
    for (const int width : sizes) {
        asked.append({width, original.height()});
    }
    const int lowest = window->minimumHeight();
    const bool hasLeastHeight = lowest > 0 && lowest < original.height();
    if (hasLeastHeight) {
        if (options.AllWidthsAtLeastHeight) {
            for (const int width : sizes) {
                asked.append({width, lowest});
            }
        } else {
            asked.append(
                {std::min(window->minimumWidth(), original.width()), lowest});
            asked.append({original.width(), lowest});
        }
    }
    QList<LayoutProblem> all;
    const auto fail = [&all, &name](const QSize& size, const QString& what) {
        all.append({.Kind = QStringLiteral("sweep"),
                    .Names = {},
                    .Window = name,
                    .Width = size.width(),
                    .Line = QStringLiteral("%1 w=%2 h=%3: %4")
                                .arg(name)
                                .arg(size.width())
                                .arg(size.height())
                                .arg(what),
                    .Height = size.height()});
    };
    const auto resize = [&](const QSize& size) {
        window->resize(size);
        return QTest::qWaitFor([&] { return window->size() == size; },
                               FRAME_MS);
    };
    if (options.NeedLeastHeight && !hasLeastHeight) {
        fail(original,
             QStringLiteral("the least height was asked for and not swept: the "
                            "window has minimumHeight %1 and is %2 high")
                 .arg(lowest)
                 .arg(original.height()));
    }
    // The layout as it is at the first size, to compare with what it is when
    // the window is back at it.
    QList<Placed> before;
    if (compare) {
        before =
            PlaceItems(scope != nullptr ? scope : window->contentItem(), allow);
        if (before.isEmpty() && (scope == nullptr || Visible(scope))) {
            // A window that is shown has items: the comparison of nothing with
            // nothing says nothing of the layout, and passes for any layout.
            fail(original,
                 QStringLiteral("no item to compare at the first size: the "
                                "layout after the sweep is not checked"));
        }
    } else {
        fail(original,
             QStringLiteral("the layout did not settle at the first size"));
    }
    for (const QSize& size : asked) {
        if (!resize(size)) {
            fail(size, QStringLiteral("the window did not take the size, it "
                                      "has %1x%2")
                           .arg(window->width())
                           .arg(window->height()));
            continue;
        }
        if (!WaitForLayout(window)) {
            fail(size, QStringLiteral("the layout did not settle"));
            continue;
        }
        if (scope != nullptr &&
            (!Visible(scope) || scope->width() <= 0 || scope->height() <= 0)) {
            fail(size,
                 QStringLiteral("the scope is not visible or has no size "
                                "(visible %1, opacity %2, %3x%4): there is "
                                "nothing to look at")
                     .arg(scope->isVisible())
                     .arg(scope->opacity())
                     .arg(Num(scope->width()), Num(scope->height())));
            continue;
        }
        const QList<LayoutProblem> found = LayoutProblems(window, allow, scope);
        for (LayoutProblem problem : found) {
            problem.Window = name;
            problem.Width = size.width();
            problem.Height = size.height();
            problem.Line = QStringLiteral("%1 w=%2 h=%3: %4")
                               .arg(name)
                               .arg(size.width())
                               .arg(size.height())
                               .arg(problem.Line);
            all.append(problem);
        }
        if (!found.isEmpty()) {
            SaveSnapshot(window, QStringLiteral("%1-w%2-h%3")
                                     .arg(name)
                                     .arg(size.width())
                                     .arg(size.height()));
        }
    }
    if (!resize(original)) {
        fail(original, QStringLiteral("the window did not take its size back"));
        return all;
    }
    if (!compare) {
        return all;
    }
    if (!WaitForLayout(window)) {
        fail(original,
             QStringLiteral("the layout did not settle at the first size "
                            "again"));
        return all;
    }
    if (hasLeastHeight && window->minimumHeight() != lowest) {
        // Back at the first size, the least height is another one: the sweep
        // took a least height that the window did not keep, and a problem at
        // it is not at the least height of the window.
        fail(original, QStringLiteral("the least height was %1 when the sweep "
                                      "began and is %2 after it")
                           .arg(lowest)
                           .arg(window->minimumHeight()));
    }
    for (const Placed& was : before) {
        // An item that is gone, or is not shown now, is not told: see the kind.
        if (was.Item == nullptr || !Visible(was.Item)) {
            continue;
        }
        const QRectF now = LayoutBox(was.Item);
        if (SameBox(was.Box, now)) {
            continue;
        }
        all.append(
            {.Kind = QStringLiteral("not-restored"),
             .Names = NamesOf(was.Item),
             .Window = name,
             .Width = original.width(),
             .Line = QStringLiteral("%1 w=%2 h=%3: not-restored: %4: was %5, "
                                    "is %6 with the window at its first size")
                         .arg(name)
                         .arg(original.width())
                         .arg(original.height())
                         .arg(Path(was.Item), Box(was.Box), Box(now)),
             .Own = was.Item->objectName(),
             .Text = IsText(was.Item) ? TextOf(was.Item) : QString(),
             .Box = now,
             .Height = original.height()});
    }
    return all;
}

QList<LayoutProblem> TakeKnown(QList<LayoutProblem>& problems,
                               const QList<Known>& known, int width,
                               int height) {
    QList<LayoutProblem> taken;
    for (auto it = problems.begin(); it != problems.end();) {
        const bool isKnown = std::ranges::any_of(known, [&](const Known& k) {
            return it->Width == width && it->Height == height &&
                   it->Kind == k.Kind && it->Concerns(k.Name);
        });
        if (isKnown) {
            taken.append(*it);
            it = problems.erase(it);
        } else {
            ++it;
        }
    }
    return taken;
}

QList<LayoutProblem> TakeIf(
    QList<LayoutProblem>& problems,
    const std::function<bool(const LayoutProblem&)>& matches) {
    QList<LayoutProblem> taken;
    for (auto it = problems.begin(); it != problems.end();) {
        if (matches(*it)) {
            taken.append(*it);
            it = problems.erase(it);
        } else {
            ++it;
        }
    }
    return taken;
}

QList<LayoutProblem> TakeSweepFailures(QList<LayoutProblem>& problems) {
    QList<LayoutProblem> taken;
    for (auto it = problems.begin(); it != problems.end();) {
        if (it->Kind == QLatin1String("sweep")) {
            taken.append(*it);
            it = problems.erase(it);
        } else {
            ++it;
        }
    }
    return taken;
}

QString Lines(const QList<LayoutProblem>& problems) {
    QStringList lines;
    for (const LayoutProblem& problem : problems) {
        lines.append(problem.Line);
    }
    return lines.join(u'\n');
}

}  // namespace roost::testing
