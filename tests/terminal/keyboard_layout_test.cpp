// The keyboard layout of the OS on the host (terminal/keyboard_layout.hpp):
// the query returns, and the watch hands its answer to NonLatinLayout and
// takes it back when it goes. How a layout is judged from its letters is in
// physical_keys_test (ScriptOfLetters). macOS answers whatever the platform
// plugin is (Text Input Sources do not go through Qt); Linux answers on xcb
// only, so under offscreen the OS says nothing and the watch case skips.

#include "terminal/keyboard_layout.hpp"

#include <QTest>
#include <QtLogging>

#include "terminal/physical_keys.hpp"

using roost::ELayoutScript;

namespace {

const char* NameOf(ELayoutScript script) {
    switch (script) {
        case ELayoutScript::Latin:
            return "Latin";
        case ELayoutScript::NonLatin:
            return "non-Latin";
        case ELayoutScript::Unknown:
            break;
    }
    return "unknown";
}

}  // namespace

class KeyboardLayoutTest : public QObject {
    Q_OBJECT

private slots:
    void TheQueryReturns() {
        const ELayoutScript script = roost::QueryOsLayout();
        qInfo("the layout of the host: %s", NameOf(script));
        QVERIFY(script == ELayoutScript::Unknown ||
                script == ELayoutScript::Latin ||
                script == ELayoutScript::NonLatin);
    }

    void TheWatchSetsTheAnswerOfTheOs() {
        const ELayoutScript script = roost::QueryOsLayout();
        if (script == ELayoutScript::Unknown) {
            QSKIP("the OS does not tell the layout here");
        }
        roost::SetOsLayout(ELayoutScript::Unknown);
        // The letters say the other layout: the OS must win.
        roost::SetNonLatinLayout(script == ELayoutScript::Latin);
        {
            const roost::OsLayoutWatch watch;
            QCOMPARE(roost::OsLayout(), script);
            QCOMPARE(roost::NonLatinLayout(),
                     script == ELayoutScript::NonLatin);
        }
        QCOMPARE(roost::OsLayout(), ELayoutScript::Unknown);
        roost::SetNonLatinLayout(false);
    }
};

QTEST_MAIN(KeyboardLayoutTest)
#include "keyboard_layout_test.moc"
