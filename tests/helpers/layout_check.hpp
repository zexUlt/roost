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
//   overlap        two visible children of one Qt Quick Layout or positioner
//                  (Row, Column, Grid, Flow) whose boxes cross by more than
//                  0.5 px both ways.
//
// An item has content when it is a Text with text, a TextInput, a TextEdit, an
// Image, or a control that is not a container (Pane, ScrollBar and what are
// derived from them are not).

#pragma once

#include <QList>
#include <QQuickWindow>
#include <QString>
#include <QStringList>

namespace roost::testing {

// One problem: its kind (the word that leads its line, or `sweep` for a width
// that was not reached or a layout that did not settle), the objectNames of the
// item and of every ancestor of it (of both items, for an overlap), and the
// line to print.
struct LayoutProblem {
    QString Kind;
    QStringList Names;
    QString Window;
    int Width = 0;
    QString Line;

    // Whether the item, or an ancestor of it, has exactly this objectName.
    bool Concerns(const QString& name) const { return Names.contains(name); }
};

// The lines of the problems, one to a line.
QString Lines(const QList<LayoutProblem>& problems);

// Fewer characters than this in a line of a wrapped text is `squeezed`.
inline constexpr int SQUEEZED_CHARS = 8;
// A label whose one line is no wider than this is meant to stay on one line:
// it on two or more is `squeezed`, however wide its lines are.
inline constexpr double SHORT_LABEL_PX = 250;

// The problems of the window now, in the order of the tree. `allow` is a list
// of objectNames: no problem is told of the item with one of them or of an item
// below it, and no overlap in which one of the two is such an item.
QList<LayoutProblem> LayoutProblems(QQuickWindow* window,
                                    const QStringList& allow = {});

// Waits until the layout has settled: the geometry of the visible items is the
// same in two frames one after another. A frame is a QQuickWindow::frameSwapped
// that the call asks for, so the polish of the items has run before it.
// False when the window gives no frame, or the geometry never rests, within the
// time.
bool WaitForLayout(QQuickWindow* window, int timeoutMs = 10000);

// The widths of a sweep: the least the window allows, the one it has, and twice
// that one, the last held to the width of the screen and to the largest the
// window allows (and never less than the one it has).
QList<int> SweepWidths(const QQuickWindow* window);

// Sets each of the widths (SweepWidths unless `widths` is given), waits for the
// layout, and takes the problems of the window at each; every line is led by
// `<name of the window> w=<width>`. The window gets its width back. With
// ROOST_TEST_SNAPSHOTS, a picture of each width that had problems is saved as
// <test function>-<name>-w<width>.png. A width that the window did not take, or
// a layout that did not settle, is a problem of the kind `sweep`.
QList<LayoutProblem> SweepProblems(QQuickWindow* window,
                                   const QStringList& allow = {},
                                   const QList<int>& widths = {});

}  // namespace roost::testing
