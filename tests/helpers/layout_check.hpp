// A check of the geometry of a window over its tree of Qt Quick items, for the
// visual defects that show at another width or in another state: a label
// squeezed by its neighbours, a text cut off or wider than its box, an item
// pushed out of the window, two items of one row on top of each other.
//
// What it looks at is the visible items (isVisible, and the opacity of the
// item and of its parents above 0). Each problem is one line, led by its kind,
// with the path of the item and the numbers. The path is the item (its
// objectName, or its type and its number among the children of its parent),
// led by its two nearest ancestors that have an objectName.
//
// The kinds:
//   truncated      a Text that says `truncated` (elided, or cut by
//                  maximumLineCount);
//   too-wide       a Text that does not wrap, whose contentWidth is more than
//                  0.5 px wider than the item;
//   squeezed       a Text that wraps and is too narrow for its words. Three
//                  rules, all heuristics but the first:
//                  - a word is broken: the item (less its padding) is narrower
//                    than the widest word of the text (words split on white
//                    space, measured with the font of the item). It has no
//                    threshold: a word that does not fit is cut however the
//                    text is meant;
//                  - fewer than SQUEEZED_CHARS characters fit in a line of a
//                    text that is on more than one line (the width of a glyph
//                    is the average one of the longest line of the text on one
//                    line). It catches a paragraph squeezed to a column;
//                  - a text with no line break and a one-line width of
//                    SHORT_LABEL_PX or less that is on more than one line. A
//                    label of a few words is meant to stay on one line, and
//                    two lines of it are a defect however wide they are. 250
//                    px is about 30 characters of the UI font: a status or a
//                    button caption, short of a sentence that is meant to wrap
//                    (the Updates offer, the first label that this caught, is
//                    "roost v9.9.9 is out" in 84 px: two lines of 9
//                    characters).
//                  None of the three looks at a Text with markup (textFormat
//                  RichText, StyledText or MarkdownText, or AutoText with text
//                  that Qt::mightBeRichText takes for rich): the characters of
//                  it are not what is on the screen;
//   outside        an item with content whose box is not within the content
//                  item of the window; with a clipping ancestor, within the
//                  part of it that shows (an item cut by the clip, even in
//                  part, is a problem), but not along the axis that a
//                  Flickable ancestor scrolls (what is scrolled away is
//                  expected). A Flickable is checked as a container itself, its
//                  own box against the clips and the window above it;
//   zero-size      an item with content that has no width or no height;
//   scroll-bar     a visible ScrollBar no longer than it is thick (a 6x6 dot:
//                  its parent never laid it out, as a ScrollView does only
//                  for the bar of its style);
//   overlap        two visible children of one Qt Quick Layout or positioner
//                  (Row, Column, Grid, Flow) whose boxes cross by more than
//                  0.5 px both ways;
//   not-restored   (only in a sweep) an item that was visible before the sweep
//                  and is visible after the window has its first size back,
//                  whose box differs by more than 0.5 px: the layout kept what
//                  a narrower or lower window made of it. What is state and
//                  not layout is not compared: what a Flickable holds is
//                  taken in the frame of its content (where it is scrolled is
//                  not the layout), a ScrollBar is not looked at (its handle
//                  follows the scroll), and an item that is visible only on
//                  one side is not told (a notice that comes and goes, a
//                  delegate that is made again, says nothing of the layout).
//
// An item has content when it is a Text with text, a TextInput, a TextEdit, an
// Image, or a control that is not a container (Pane, ScrollBar and what are
// derived from them are not).

#pragma once

#include <QList>
#include <QQuickWindow>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QStringList>

#include <functional>

namespace roost::testing {

// One problem: its kind (the word that leads its line, or `sweep` for a size
// that was not reached or a layout that did not settle), the objectNames of the
// item and of every ancestor of it (of both items, for an overlap), and the
// line to print. The width and the height are those of the window when the
// problem was seen (for `not-restored`, those it has been given back).
struct LayoutProblem {
    QString Kind;
    QStringList Names;
    QString Window;
    int Width = 0;
    QString Line;
    // The item itself: its own objectName (empty when it has none), its text
    // (a Text only), its box in the scene (for an overlap, the box of both),
    // and, for `outside`, the part of the scene that it had to be within. With
    // a scope, also the box of the scope. Empty boxes where they do not apply.
    QString Own = {};
    QString Text = {};
    QRectF Box = {};
    QRectF Shown = {};
    QRectF Scope = {};
    int Height = 0;
    // The width and the height of the item as it has them, a negative one as it
    // is (a box in the scene is normalised and has none). Empty for an overlap
    // and for what is not of one item.
    QSizeF Size = {};

    // Whether the item, or an ancestor of it, has exactly this objectName.
    bool Concerns(const QString& name) const { return Names.contains(name); }
    // Whether the item itself, not an ancestor, has exactly this objectName.
    bool Is(const QString& name) const { return Own == name; }
};

// The lines of the problems, one to a line.
QString Lines(const QList<LayoutProblem>& problems);

// Fewer characters than this in a line of a wrapped text is `squeezed`.
inline constexpr int SQUEEZED_CHARS = 8;
// A label whose one line is no wider than this is meant to stay on one line:
// it on two or more is `squeezed`, however wide its lines are.
inline constexpr double SHORT_LABEL_PX = 250;

// The problems of the window now, in the order of the tree. The tree is the
// whole of the window: the content item, and the overlay under it, where the
// popups and dialogs of the window have their items. `allow` is a list of
// objectNames: no problem is told of the item with one of them or of an item
// below it, and no overlap in which one of the two is such an item. With
// `scope`, an item of the window (the popupItem of a dialog, say), only it and
// the items below it are looked at; what the window and the clips above it
// show is still the window's.
QList<LayoutProblem> LayoutProblems(QQuickWindow* window,
                                    const QStringList& allow = {},
                                    QQuickItem* scope = nullptr);

// Waits until the layout has settled: the geometry of the visible items is the
// same in two frames one after another. A frame is a QQuickWindow::frameSwapped
// that the call asks for, so the polish of the items has run before it.
// False when the window gives no frame, or the geometry never rests, within the
// time.
bool WaitForLayout(QQuickWindow* window, int timeoutMs = 10000);

// The widths of a sweep: the least the window allows, the one it has, and twice
// that one, the last held to the width of the screen and to the largest the
// window allows (and never less than the one it has). With `between`, that many
// widths more, evenly spaced between the least and the one it has: a layout
// that breaks only in a range of widths (a breakpoint, a wrap that kicks in) is
// not seen from three points.
QList<int> SweepWidths(const QQuickWindow* window, int between = 0);

// What a sweep is asked to do besides the widths at the height of the window.
struct SweepOptions {
    // The caller depends on the least height being swept (the main window: its
    // panels are judged there). A window that has none (minimumHeight 0, or not
    // below its own height) is then a problem of the kind `sweep`, not a sweep
    // that skips the heights without a word.
    bool NeedLeastHeight = false;
    // Every width of the sweep at the least height, not only the least width
    // and the one the window has: a breakpoint of the layout that is in a range
    // of widths shows at the least height too.
    bool AllWidthsAtLeastHeight = false;
};

// Sets each of the widths (SweepWidths unless `widths` is given) at the height
// the window has, waits for the layout, and takes the problems of the window at
// each. Then, when the window has a least height (minimumHeight above 0; a
// window with none has no height that is the least it allows, and is swept at
// its own), the least width and the width it has, at the least height. Every
// line is led by `<name of the window> w=<width> h=<height>`. The window gets
// its size back, and the layout is compared with the one before the sweep: what
// is not the same is `not-restored`. With ROOST_TEST_SNAPSHOTS, a picture of
// each size that had problems is saved as
// <test function>-<name>-w<width>-h<height>.png. A size that the window did not
// take, or a layout that did not settle, is a problem of the kind `sweep`. With
// `scope`
// (see LayoutProblems) the name is `<window>+<scopeName>`, the scopeName being
// the objectName of the scope unless it is given; the tree is not renamed. A
// scope that at a width is not visible, is transparent or has no size is a
// problem of the kind `sweep` too: the check had nothing to look at, and so is
// a scope that is shown with no item to compare when the window has its size
// back. See SweepOptions for what the caller can ask of the heights.
QList<LayoutProblem> SweepProblems(QQuickWindow* window,
                                   const QStringList& allow = {},
                                   const QList<int>& widths = {},
                                   QQuickItem* scope = nullptr,
                                   const QString& scopeName = {},
                                   const SweepOptions& options = {});

// A defect that is known and is tracked: the kind of the problem and the
// objectName of the item, or of an ancestor of it, compared as a whole.
struct Known {
    QString Kind;
    QString Name;
};

// The problems that are one of the known ones, at the width and the height,
// taken out of the list and returned.
QList<LayoutProblem> TakeKnown(QList<LayoutProblem>& problems,
                               const QList<Known>& known, int width,
                               int height);

// The problems for which `matches` is true, taken out of the list and returned:
// a known defect that is told by more than the kind and the name (the box, the
// text).
QList<LayoutProblem> TakeIf(
    QList<LayoutProblem>& problems,
    const std::function<bool(const LayoutProblem&)>& matches);

// The problems of a width that was not reached or a layout that did not settle:
// the check did not look, so it says nothing, and the case fails.
QList<LayoutProblem> TakeSweepFailures(QList<LayoutProblem>& problems);

}  // namespace roost::testing
