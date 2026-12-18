// The fonts follow the document `settings` (design.md §5): terminalFont
// {family, size} and uiFontSize. The window is the real one (the real roostd,
// the real panels, a fake `claude` whose `attach` runs fake_tui), so that a
// font written to the settings is seen where it matters: the cell and the grid
// of the terminal, the size that the TUI reads from its PTY, the fonts of the
// items of the window, and the strip of problems.

#include <QFontDatabase>
#include <QGuiApplication>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>

#include <memory>

#include "core/theme_source.hpp"
#include "helpers/sessions_window.hpp"
#include "qml_api/theme.hpp"
#include "terminal/renderer.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// A size that is not the default one and gives a visibly bigger cell.
constexpr double BIG_SIZE = 30;

// The family of a font that is installed and fixed pitch, or empty.
QString MonospaceFamily() {
    for (const QString& family : QFontDatabase::families()) {
        if (IsFixedPitch(QFont(family))) {
            return family;
        }
    }
    return {};
}

// The family of a font that is installed and proportional, or empty: one that
// the theme takes (hasFamily), not a hidden one (a dot name of the system),
// and not `except`.
QString ProportionalFamily(const QString& except = {}) {
    for (const QString& family : QFontDatabase::families()) {
        if (!family.startsWith(u'.') && QFontDatabase::hasFamily(family) &&
            family != except && !IsFixedPitch(QFont(family))) {
            return family;
        }
    }
    return {};
}

// {"uiFont": {"family": family}} for the settings; `family` undefined is an
// empty object.
QJsonObject UiFont(const QJsonValue& family) {
    QJsonObject font;
    if (!family.isUndefined()) {
        font.insert("family", family);
    }
    return {{"uiFont", font}};
}

}  // namespace

class FontSettingsTest : public SessionsWindow {
    Q_OBJECT

private:
    void WriteSettings(const QJsonObject& settings) {
        const QFuture<rpc::Result> writing =
            Api_->Store().Set(QStringLiteral("settings"), settings);
        QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
        QVERIFY(writing.result());
    }

    static QJsonObject TerminalFont(const QJsonValue& family,
                                    const QJsonValue& size) {
        QJsonObject font;
        if (!family.isUndefined()) {
            font.insert("family", family);
        }
        if (!size.isUndefined()) {
            font.insert("size", size);
        }
        return {{"terminalFont", font}};
    }

    // The item named `name` below `parent` in the visual tree: the delegates of
    // a Repeater and the content of a dialog are not in the tree of QObjects
    // that findChild() walks.
    static QQuickItem* VisualChild(QQuickItem* parent, const QString& name) {
        if (parent == nullptr) {
            return nullptr;
        }
        for (QQuickItem* child : parent->childItems()) {
            if (child->objectName() == name) {
                return child;
            }
            if (QQuickItem* found = VisualChild(child, name)) {
                return found;
            }
        }
        return nullptr;
    }

    // The settings the theme has problems with, in the order it lists them.
    QStringList ProblemSettings() {
        QStringList settings;
        for (const QVariant& problem :
             Singleton_->theme()->settingsProblems()) {
            settings.append(problem.toMap().value("setting").toString());
        }
        return settings;
    }

    // What the strip of problems shows.
    QStringList Shown() {
        return Root()->property("shownProblems").toStringList();
    }

    // Whether the strip of problems is on the screen.
    bool StripShown() {
        const auto* const strip =
            Root()->findChild<QQuickItem*>("problemsStrip");
        return strip != nullptr && strip->isVisible();
    }

    // The window with a session open in its terminal.
    void BootOpen() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenRow(0);
    }

private slots:
    void init() { Prepare(); }

    void cleanup() { Teardown(); }

    // The reader of the settings, with no window: absent keys are the
    // defaults without a problem, and every bad value is a problem.
    void SettingsAreCheckedByTheReader_data() {
        QTest::addColumn<QJsonObject>("settings");
        QTest::addColumn<QString>("family");
        QTest::addColumn<double>("terminalSize");
        QTest::addColumn<double>("uiSize");
        QTest::addColumn<int>("problems");

        QTest::newRow("none") << QJsonObject{} << "" << 0.0 << 0.0 << 0;
        QTest::newRow("all")
            << QJsonObject{{"terminalFont",
                            QJsonObject{{"family", "Foo"}, {"size", 14.5}}},
                           {"uiFontSize", 11}}
            << "Foo" << 14.5 << 11.0 << 0;
        QTest::newRow("size only") << TerminalFont(QJsonValue::Undefined, 16)
                                   << "" << 16.0 << 0.0 << 0;
        QTest::newRow("lower bound")
            << QJsonObject{{"uiFontSize", MIN_FONT_SIZE}} << "" << 0.0
            << MIN_FONT_SIZE << 0;
        QTest::newRow("upper bound")
            << QJsonObject{{"uiFontSize", MAX_FONT_SIZE}} << "" << 0.0
            << MAX_FONT_SIZE << 0;
        QTest::newRow("zero size")
            << TerminalFont("Foo", 0) << "Foo" << 0.0 << 0.0 << 1;
        QTest::newRow("negative size")
            << TerminalFont("Foo", -3) << "Foo" << 0.0 << 0.0 << 1;
        QTest::newRow("below the lower bound")
            << QJsonObject{{"uiFontSize", MIN_FONT_SIZE - 0.5}} << "" << 0.0
            << 0.0 << 1;
        QTest::newRow("absurd size")
            << TerminalFont("Foo", 100000) << "Foo" << 0.0 << 0.0 << 1;
        QTest::newRow("size is a string")
            << TerminalFont("Foo", "12") << "Foo" << 0.0 << 0.0 << 1;
        QTest::newRow("ui size is a bool")
            << QJsonObject{{"uiFontSize", true}} << "" << 0.0 << 0.0 << 1;
        QTest::newRow("family is a number")
            << TerminalFont(12, 14) << "" << 14.0 << 0.0 << 1;
        QTest::newRow("generic monospace")
            << TerminalFont("monospace", 14) << "monospace" << 14.0 << 0.0 << 0;
        QTest::newRow("generic monospace, any case")
            << TerminalFont("MonoSpace", 14) << "MonoSpace" << 14.0 << 0.0 << 0;
        QTest::newRow("family is empty")
            << TerminalFont("  ", 14) << "" << 14.0 << 0.0 << 1;
        QTest::newRow("terminalFont is a string")
            << QJsonObject{{"terminalFont", "Menlo"}} << "" << 0.0 << 0.0 << 1;
        QTest::newRow("two problems")
            << QJsonObject{{"terminalFont", QJsonObject{{"size", -1}}},
                           {"uiFontSize", "big"}}
            << "" << 0.0 << 0.0 << 2;
    }

    void SettingsAreCheckedByTheReader() {
        QFETCH(QJsonObject, settings);
        QFETCH(QString, family);
        QFETCH(double, terminalSize);
        QFETCH(double, uiSize);
        QFETCH(int, problems);
        const FontSettings fonts = ResolveFontSettings(settings);
        QCOMPARE(fonts.TerminalFamily, family);
        QCOMPARE(fonts.TerminalSize, terminalSize);
        QCOMPARE(fonts.UiSize, uiSize);
        QCOMPARE(fonts.Problems.size(), problems);
    }

    // The window font of the document: the family as written, a size that
    // stays in uiFontSize (an old document has nothing else), a problem for
    // what is not a name or not an object.
    void TheReaderTakesTheWindowFontFamily_data() {
        QTest::addColumn<QJsonObject>("settings");
        QTest::addColumn<QString>("family");
        QTest::addColumn<double>("uiSize");
        QTest::addColumn<int>("problems");

        QTest::newRow("an old document")
            << QJsonObject{{"uiFontSize", 15}} << "" << 15.0 << 0;
        QTest::newRow("a family") << UiFont("Foo") << "Foo" << 0.0 << 0;
        QTest::newRow("a family and a size")
            << QJsonObject{{"uiFont", QJsonObject{{"family", " Foo "}}},
                           {"uiFontSize", 15}}
            << "Foo" << 15.0 << 0;
        QTest::newRow("the terminal's") << UiFont(UI_FONT_SAME_AS_TERMINAL)
                                        << UI_FONT_SAME_AS_TERMINAL << 0.0 << 0;
        QTest::newRow("no family")
            << UiFont(QJsonValue::Undefined) << "" << 0.0 << 0;
        QTest::newRow("family is a number") << UiFont(12) << "" << 0.0 << 1;
        QTest::newRow("family is blank") << UiFont("  ") << "" << 0.0 << 1;
        QTest::newRow("uiFont is a string")
            << QJsonObject{{"uiFont", "Foo"}} << "" << 0.0 << 1;
    }

    void TheReaderTakesTheWindowFontFamily() {
        QFETCH(QJsonObject, settings);
        QFETCH(QString, family);
        QFETCH(double, uiSize);
        QFETCH(int, problems);
        const FontSettings fonts = ResolveFontSettings(settings);
        QCOMPARE(fonts.UiFamily, family);
        QCOMPARE(fonts.UiSize, uiSize);
        QCOMPARE(fonts.Problems.size(), problems);
    }

    // Without settings the fonts are what the window had before: the system
    // monospace font for the terminal (also what the item has by itself), the
    // application's default font for the window, and no problem.
    void WithoutSettingsTheFontsAreToday() {
        FailOnWarnings();
        const QFont application = QGuiApplication::font();
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        const Theme* const theme = Singleton_->theme();
        QCOMPARE(theme->terminalFont(), DefaultTerminalFont());
        QCOMPARE(theme->uiFont(), application);
        QCOMPARE(QGuiApplication::font(), application);
        QCOMPARE(Terminal()->font(), DefaultTerminalFont());
        QVERIFY(theme->settingsProblems().isEmpty());
        QVERIFY(Shown().isEmpty());
        QVERIFY(!StripShown());
    }

    // A size written to the settings changes the cell and the grid of the open
    // terminal, and the new grid is the PTY's size: the TUI, which redraws its
    // size line at SIGWINCH, shows it. Removing the key brings the old font
    // back.
    void TheTerminalSizeChangesTheCellTheGridAndThePty() {
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        TerminalItem* const terminal = Terminal();
        const qreal cellWidth = terminal->cellWidth();
        const qreal cellHeight = terminal->cellHeight();
        const int columns = terminal->columns();
        const int rows = terminal->rows();
        const QString before =
            QStringLiteral("size %1x%2").arg(columns).arg(rows);
        QTRY_VERIFY_WITH_TIMEOUT(ScreenNow().contains(before), TIMEOUT_MS);

        WriteSettings(TerminalFont(QJsonValue::Undefined, BIG_SIZE));

        QTRY_VERIFY_WITH_TIMEOUT(terminal->cellWidth() > cellWidth, TIMEOUT_MS);
        QVERIFY(terminal->cellHeight() > cellHeight);
        QVERIFY(terminal->columns() < columns);
        QVERIFY(terminal->rows() < rows);
        QCOMPARE(terminal->font().pointSizeF(), BIG_SIZE);
        const QString after = QStringLiteral("size %1x%2")
                                  .arg(terminal->columns())
                                  .arg(terminal->rows());
        QTRY_VERIFY_WITH_TIMEOUT(ScreenNow().contains(after), TIMEOUT_MS);
        QVERIFY(Shown().isEmpty());

        // The key is gone: today's font, today's grid.
        WriteSettings({});
        QTRY_COMPARE_WITH_TIMEOUT(terminal->cellWidth(), cellWidth, TIMEOUT_MS);
        QCOMPARE(terminal->columns(), columns);
        QCOMPARE(terminal->rows(), rows);
        QCOMPARE(terminal->font(), DefaultTerminalFont());
        QTRY_VERIFY_WITH_TIMEOUT(ScreenNow().contains(before), TIMEOUT_MS);
    }

    // A family that is installed and monospace is the font of the terminal,
    // at the size of today when the size is not given.
    void AMonospaceFamilyIsTaken() {
        const QString family = MonospaceFamily();
        if (family.isEmpty()) {
            QSKIP("no fixed pitch font is installed");
        }
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        WriteSettings(TerminalFont(family, 15));
        QTRY_COMPARE_WITH_TIMEOUT(Terminal()->font().family(), family,
                                  TIMEOUT_MS);
        QCOMPARE(Terminal()->font().pointSizeF(), 15.0);
        QVERIFY(Shown().isEmpty());
    }

    // A proportional family, and a family that is not installed, are the
    // system monospace font, with one problem in the strip; the problem is
    // gone when the setting is fixed.
    void ABadFamilyIsTheSystemMonospaceWithAProblem_data() {
        QTest::addColumn<QString>("family");
        QTest::newRow("proportional") << ProportionalFamily();
        QTest::newRow("missing") << QStringLiteral("No Such Font Family 4711");
    }

    void ABadFamilyIsTheSystemMonospaceWithAProblem() {
        QFETCH(QString, family);
        if (family.isEmpty()) {
            QSKIP("no proportional font is installed");
        }
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        TerminalItem* const terminal = Terminal();
        QVERIFY(!StripShown());

        WriteSettings(TerminalFont(family, BIG_SIZE));

        // The size is taken, the family is not.
        QTRY_COMPARE_WITH_TIMEOUT(Shown().size(), 1, TIMEOUT_MS);
        QCOMPARE(Shown().first(),
                 QString("settings.terminalFont.family \"%1\" is ignored: it "
                         "is not an installed monospace font; the system "
                         "monospace font is used")
                     .arg(family));
        QCOMPARE(ProblemSettings(), QStringList{"terminalFont"});
        QVERIFY(StripShown());
        QVERIFY(IsFixedPitch(terminal->font()));
        QCOMPARE(terminal->font().pointSizeF(), BIG_SIZE);
        QCOMPARE(terminal->font().family(), DefaultTerminalFont().family());
        QCOMPARE(Singleton_->theme()->terminalFont(), terminal->font());

        // Fixed: the problem goes, and so does the strip.
        WriteSettings(TerminalFont(QJsonValue::Undefined, BIG_SIZE));
        QTRY_VERIFY_WITH_TIMEOUT(Shown().isEmpty(), TIMEOUT_MS);
        QVERIFY(!StripShown());
    }

    // A size that is not usable is the default size with one problem, the
    // same rule as for the family; the problem goes with a good size.
    void ABadSizeIsTheDefaultSizeWithAProblem_data() {
        QTest::addColumn<QJsonValue>("size");
        QTest::newRow("zero") << QJsonValue(0);
        QTest::newRow("negative") << QJsonValue(-12);
        QTest::newRow("absurd") << QJsonValue(5000);
        QTest::newRow("string") << QJsonValue("twelve");
    }

    void ABadSizeIsTheDefaultSizeWithAProblem() {
        QFETCH(QJsonValue, size);
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        WriteSettings(TerminalFont(QJsonValue::Undefined, BIG_SIZE));
        QTRY_COMPARE_WITH_TIMEOUT(Terminal()->font().pointSizeF(), BIG_SIZE,
                                  TIMEOUT_MS);

        WriteSettings({{"terminalFont", QJsonObject{{"size", size}}},
                       {"uiFontSize", size}});

        QTRY_COMPARE_WITH_TIMEOUT(Shown().size(), 2, TIMEOUT_MS);
        QCOMPARE(Terminal()->font(), DefaultTerminalFont());
        QCOMPARE(Shown().at(0),
                 QString("settings.terminalFont.size is ignored: it must be a "
                         "number from 6 to 72; the default size is used"));
        QCOMPARE(Shown().at(1),
                 QString("settings.uiFontSize is ignored: it must be a number "
                         "from 6 to 72; the default size is used"));
        // Each entry names the key of the document it is about.
        QCOMPARE(ProblemSettings(),
                 (QStringList{"terminalFont", "uiFontSize"}));

        WriteSettings(TerminalFont(QJsonValue::Undefined, 14));
        QTRY_VERIFY_WITH_TIMEOUT(Shown().isEmpty(), TIMEOUT_MS);
        QCOMPARE(Terminal()->font().pointSizeF(), 14.0);
    }

    // The UI font is the font of the window: its Controls, and the Labels of
    // the panels, which inherit it.
    void TheUiFontSizeIsTheSizeOfTheWindow() {
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        auto* const button = Root()->findChild<QQuickItem*>("retryButton");
        auto* const text =
            Slot(LIST)->findChild<QQuickItem*>("placeholderText");
        auto* const panelText =
            Slot(LIST)->findChild<QQuickItem*>("panelHeaderTitle");
        // The chips of the strip, the prompt input beside its label (a
        // TextInput takes no font from the window) and the text of the bug
        // report dialog (a TextEdit) are not Controls: each is bound.
        auto* const tab = VisualChild(PanelOf(LIST), "sessionsTab");
        auto* const prompt = VisualChild(PanelOf(LIST), "sessionsPromptInput");
        auto* const dialog = Root()->findChild<QObject*>("bugReportDialog");
        QVERIFY(dialog != nullptr);
        auto* const report =
            VisualChild(dialog->property("contentItem").value<QQuickItem*>(),
                        "zipPathText");
        QVERIFY(button != nullptr && text != nullptr && panelText != nullptr);
        QVERIFY(tab != nullptr && prompt != nullptr && report != nullptr);
        const auto sizeOf = [](const QQuickItem* item) {
            return item->property("font").value<QFont>().pointSizeF();
        };
        const auto fontOf = [](const QQuickItem* item) {
            return item->property("font").value<QFont>();
        };
        // The button of the strip is a FormButton: on the type scale
        // (`rowFont`, a share of the size of the window), not the font of the
        // window.
        const qreal before = Singleton_->theme()->uiFont().pointSizeF();
        const qreal buttonBefore = sizeOf(button);
        QCOMPARE(buttonBefore, Singleton_->theme()->rowFont().pointSizeF());
        // The placeholder of a slot is on the type scale (`metaFont`, a share
        // of the size of the window), not the font of the window itself.
        const qreal placeholderBefore = sizeOf(text);
        QCOMPARE(placeholderBefore,
                 Singleton_->theme()->metaFont().pointSizeF());
        // The chip and the prompt input as they are before the change: the
        // reset has to bring them back to these, not to what the theme says.
        const qreal chipBefore = sizeOf(tab);
        const QFont promptBefore = fontOf(prompt);
        const qreal bigger = before + 9;

        WriteSettings({{"uiFontSize", bigger}});

        QTRY_COMPARE_WITH_TIMEOUT(Singleton_->theme()->uiFont().pointSizeF(),
                                  bigger, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(sizeOf(button),
                                  Singleton_->theme()->rowFont().pointSizeF(),
                                  TIMEOUT_MS);
        QVERIFY(sizeOf(button) > buttonBefore);
        QCOMPARE(sizeOf(text), Singleton_->theme()->metaFont().pointSizeF());
        QVERIFY(sizeOf(text) > placeholderBefore);
        // The header title and the chips are on the type scale: the font of the
        // theme, a share of the size of the window.
        QCOMPARE(fontOf(panelText), Singleton_->theme()->headingFont());
        // The current chip is DemiBold: the size is the share, not the weight.
        QCOMPARE(sizeOf(tab), Singleton_->theme()->metaFont().pointSizeF());
        QCOMPARE(fontOf(prompt), Singleton_->theme()->rowFont());
        QCOMPARE(sizeOf(report), bigger);
        QCOMPARE(Singleton_->theme()->uiFont().pointSizeF(), bigger);
        QCOMPARE(QGuiApplication::font().pointSizeF(), before);
        QVERIFY(Shown().isEmpty());
        // The terminal has a font of its own.
        QCOMPARE(Terminal()->font(), DefaultTerminalFont());

        WriteSettings({});
        QTRY_COMPARE_WITH_TIMEOUT(sizeOf(button), buttonBefore, TIMEOUT_MS);
        QCOMPARE(sizeOf(text), placeholderBefore);
        QCOMPARE(sizeOf(tab), chipBefore);
        QCOMPARE(fontOf(prompt), promptBefore);
        QCOMPARE(sizeOf(report), before);
    }

    // The list of the settings: every family in it is installed and fixed
    // pitch, none is hidden, and the check for one family agrees.
    void TheListOfFamiliesHasOnlyInstalledMonospaceOnes() {
        const QStringList listed = InstalledMonospaceFamilies();
        if (listed.isEmpty()) {
            QSKIP("no fixed-pitch font is installed");
        }
        QCOMPARE(QSet<QString>(listed.begin(), listed.end()).size(),
                 listed.size());
        for (const QString& family : listed) {
            QVERIFY2(QFontDatabase::hasFamily(family), qPrintable(family));
            QVERIFY2(IsFixedPitch(QFont(family)), qPrintable(family));
            QVERIFY2(!family.startsWith(u'.'), qPrintable(family));
            QVERIFY2(IsInstalledMonospaceFamily(family), qPrintable(family));
        }
        // Every installed fixed-pitch family that is not hidden is there.
        for (const QString& family : QFontDatabase::families()) {
            if (!family.startsWith(u'.') && QFontDatabase::hasFamily(family) &&
                IsFixedPitch(QFont(family))) {
                QVERIFY2(listed.contains(family), qPrintable(family));
            }
        }
        const QString proportional = ProportionalFamily();
        if (!proportional.isEmpty()) {
            QVERIFY(!listed.contains(proportional));
            QVERIFY(!IsInstalledMonospaceFamily(proportional));
        }
        QVERIFY(!IsInstalledMonospaceFamily("Roost No Such Family"));
        QVERIFY(!IsInstalledMonospaceFamily(QStringLiteral("monospace")));
        // QML reads the same list from the theme.
        QCOMPARE(Theme::monospaceFamilies(), listed);
        QVERIFY(Theme::isMonospaceFamily(listed.first()));
    }

    // The generic name of the system monospace font is not an installed
    // family to QFontDatabase, and not a problem either.
    void TheGenericMonospaceIsTheSystemMonospace() {
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        WriteSettings(TerminalFont("Monospace", BIG_SIZE));

        QTRY_COMPARE_WITH_TIMEOUT(Terminal()->font().pointSizeF(), BIG_SIZE,
                                  TIMEOUT_MS);
        QCOMPARE(Terminal()->font().family(), DefaultTerminalFont().family());
        QVERIFY(Shown().isEmpty());
    }

    // The window font family is the family of the window: the theme's font and
    // the scale, and the items drawn with them (the Controls, the title of the
    // panel). System is the application's font, a missing family is the system
    // font with one warning and one problem, which a good family removes.
    void TheWindowFontFamilyIsTheFamilyOfTheWindow() {
        const QString system = QGuiApplication::font().family();
        const QString family = ProportionalFamily(system);
        if (family.isEmpty()) {
            QSKIP(
                "no proportional font is installed other than the system one");
        }
        FailOnWarnings();
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        const Theme* const theme = Singleton_->theme();
        auto* const button = Root()->findChild<QQuickItem*>("retryButton");
        auto* const title =
            Slot(LIST)->findChild<QQuickItem*>("panelHeaderTitle");
        QVERIFY(button != nullptr && title != nullptr);
        const auto familyOf = [](const QQuickItem* item) {
            return item->property("font").value<QFont>().family();
        };
        QCOMPARE(familyOf(button), system);

        WriteSettings(UiFont(family));

        QTRY_COMPARE_WITH_TIMEOUT(familyOf(button), family, TIMEOUT_MS);
        QCOMPARE(theme->uiFont().family(), family);
        for (const QFont& font :
             {theme->titleFont(), theme->headingFont(), theme->groupFont(),
              theme->rowFont(), theme->metaFont(), theme->smallFont()}) {
            QCOMPARE(font.family(), family);
        }
        QTRY_COMPARE_WITH_TIMEOUT(familyOf(title), family, TIMEOUT_MS);
        // The size is the system size, and the terminal keeps its font.
        QCOMPARE(theme->uiFont().pointSizeF(),
                 QGuiApplication::font().pointSizeF());
        QCOMPARE(Terminal()->font(), DefaultTerminalFont());
        QVERIFY(Shown().isEmpty());

        // The size in its own key goes with the family.
        WriteSettings(
            {{"uiFont", QJsonObject{{"family", family}}}, {"uiFontSize", 17}});
        QTRY_COMPARE_WITH_TIMEOUT(theme->uiFont().pointSizeF(), 17.0,
                                  TIMEOUT_MS);
        // The button is on the type scale: a share of the 17.
        QTRY_COMPARE_WITH_TIMEOUT(
            button->property("font").value<QFont>().pointSizeF(),
            theme->rowFont().pointSizeF(), TIMEOUT_MS);
        QCOMPARE(familyOf(button), family);

        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("settings\\.uiFont\\.family.*Roost No Such"));
        WriteSettings(UiFont("Roost No Such Family 4711"));

        QTRY_COMPARE_WITH_TIMEOUT(familyOf(button), system, TIMEOUT_MS);
        QCOMPARE(theme->uiFont().family(), system);
        QCOMPARE(theme->titleFont().family(), system);
        QCOMPARE(ProblemSettings(), QStringList{"uiFont"});
        // The strip is its own binding: it gets the problem on its own turn.
        QTRY_COMPARE_WITH_TIMEOUT(Shown().size(), 1, TIMEOUT_MS);
        QCOMPARE(Shown().first(),
                 QString("settings.uiFont.family \"Roost No Such Family "
                         "4711\" is ignored: it is not an installed font; the "
                         "system font is used"));

        WriteSettings(UiFont(family));
        QTRY_COMPARE_WITH_TIMEOUT(familyOf(button), family, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown().isEmpty(), TIMEOUT_MS);

        WriteSettings({});
        QTRY_COMPARE_WITH_TIMEOUT(familyOf(button), system, TIMEOUT_MS);
        QCOMPARE(theme->uiFont(), QGuiApplication::font());
    }

    // "Same as terminal" is the family of the terminal font, and changes with
    // it: back to the system monospace font when the terminal's goes.
    void TheWindowFontSameAsTheTerminalFollowsIt() {
        const QString mono = MonospaceFamily();
        if (mono.isEmpty() || mono == DefaultTerminalFont().family()) {
            QSKIP("no monospace family other than the default one");
        }
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        const Theme* const theme = Singleton_->theme();
        auto* const button = Root()->findChild<QQuickItem*>("retryButton");
        QVERIFY(button != nullptr);
        const auto familyOf = [](const QQuickItem* item) {
            return item->property("font").value<QFont>().family();
        };
        const QString system = QGuiApplication::font().family();

        QJsonObject settings = UiFont(UI_FONT_SAME_AS_TERMINAL);
        settings.insert("terminalFont", QJsonObject{{"family", mono}});
        WriteSettings(settings);

        QTRY_COMPARE_WITH_TIMEOUT(familyOf(button), mono, TIMEOUT_MS);
        QCOMPARE(theme->uiFont().family(), mono);
        QCOMPARE(theme->rowFont().family(), mono);
        QVERIFY(Shown().isEmpty());

        // The terminal's family goes: the window follows to the default one.
        WriteSettings(UiFont(UI_FONT_SAME_AS_TERMINAL));
        QTRY_COMPARE_WITH_TIMEOUT(familyOf(button),
                                  DefaultTerminalFont().family(), TIMEOUT_MS);
        QCOMPARE(theme->uiFont().family(), DefaultTerminalFont().family());

        // Not the terminal's any more: the system font.
        WriteSettings({});
        QTRY_COMPARE_WITH_TIMEOUT(familyOf(button), system, TIMEOUT_MS);
    }

    // The list of the window font: all installed families, the proportional
    // ones too, none hidden.
    void TheListOfWindowFontFamiliesHasTheInstalledOnes() {
        const QStringList listed = Theme::fontFamilies();
        QVERIFY(!listed.isEmpty());
        for (const QString& family : listed) {
            QVERIFY2(QFontDatabase::hasFamily(family), qPrintable(family));
            QVERIFY2(!family.startsWith(u'.'), qPrintable(family));
        }
        const QString proportional = ProportionalFamily();
        if (!proportional.isEmpty()) {
            QVERIFY(listed.contains(proportional));
        }
    }

    // The settings window marks a family by the check the theme takes it by,
    // not by the list: the case does not matter and a family that the list
    // leaves out is still taken.
    void TheThemeTakesAFamilyInAnyCase() {
        const QString family = ProportionalFamily();
        if (family.isEmpty()) {
            QSKIP("no proportional font is installed");
        }
        QVERIFY(Theme::hasFontFamily(family));
        QVERIFY(Theme::hasFontFamily(family.toUpper()));
        QVERIFY(Theme::hasFontFamily(family.toLower()));
        QVERIFY(!Theme::hasFontFamily("Roost No Such Family 4711"));
    }

    // Every window follows the document: a second one, over its own API and
    // engine, has the fonts of the same write.
    void AnotherWindowFollowsToo() {
        BootOpen();
        if (QTest::currentTestFailed()) {
            return;
        }
        api::Api other;
        QQmlEngine engine;
        auto* const singleton =
            engine.singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(singleton != nullptr);
        singleton->setApi(other);
        other.Connect(SocketPath());
        QTRY_VERIFY_WITH_TIMEOUT(other.IsConnected(), TIMEOUT_MS);

        WriteSettings(TerminalFont(QJsonValue::Undefined, BIG_SIZE));

        QTRY_COMPARE_WITH_TIMEOUT(
            singleton->theme()->terminalFont().pointSizeF(), BIG_SIZE,
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Terminal()->font().pointSizeF(), BIG_SIZE,
                                  TIMEOUT_MS);

        // The window of `roost --session`, over the same theme: its terminal
        // item has the font of the theme too.
        QQmlComponent component(&engine, "Roost.Shell", "SessionMain");
        std::unique_ptr<QObject> window(component.create());
        QVERIFY2(window != nullptr, qPrintable(component.errorString()));
        auto* const item =
            window->findChild<TerminalItem*>(QStringLiteral("terminal"));
        QVERIFY(item != nullptr);
        QCOMPARE(item->font(), singleton->theme()->terminalFont());
        QCOMPARE(item->font().pointSizeF(), BIG_SIZE);

        WriteSettings({});
        QTRY_COMPARE_WITH_TIMEOUT(item->font(), DefaultTerminalFont(),
                                  TIMEOUT_MS);
    }
};

QTEST_MAIN(FontSettingsTest)
#include "font_settings_test.moc"
