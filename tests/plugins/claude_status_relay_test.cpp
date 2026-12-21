// The relay of the status line of Claude Code (ADR 017): the wrapper and its
// unwrap, the textual edit of settings.json, and the wrapped command run by
// the real /bin/sh (and /bin/dash) with the recorded input. Temporary
// directories only: the settings of the person are never touched.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include "claude/backend/status_relay.hpp"

constexpr int TIMEOUT_MS = 10000;

using namespace roost::claude;

namespace {

struct Ran {
    QByteArray Out;
    int Code = -1;
    bool Crashed = false;
};

// What Claude Code does with `command`: `/bin/sh -c`, the input on stdin.
Ran RunShell(const QString& command, const QByteArray& input,
             const QString& program = QStringLiteral("/bin/sh")) {
    QProcess shell;
    shell.start(program, {QStringLiteral("-c"), command});
    if (!shell.waitForStarted(TIMEOUT_MS)) {
        qFatal("cannot start /bin/sh");
    }
    shell.write(input);
    shell.closeWriteChannel();
    if (!shell.waitForFinished(TIMEOUT_MS)) {
        shell.kill();
        qFatal("the command did not finish");
    }
    return {.Out = shell.readAllStandardOutput(),
            .Code = shell.exitCode(),
            .Crashed = shell.exitStatus() != QProcess::NormalExit};
}

QByteArray Why(const RelayResult& result) {
    return result ? QByteArray("ok") : result.error().Message.toUtf8();
}

// Qt reports the owner bits twice (Owner and User): the Owner ones only.
QFile::Permissions Mode(const QString& path) {
    return QFileInfo(path).permissions() &
           ~(QFile::ReadUser | QFile::WriteUser | QFile::ExeUser);
}

QByteArray ReadAll(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

}  // namespace

class ClaudeStatusRelayTest : public QObject {
    Q_OBJECT

private:
    // The recorded input of a status line (tests/fixtures/claude_status_line).
    static QByteArray Recorded() {
        QFile file(QStringLiteral(
            FIXTURES_DIR "/claude_status_line/input_rate_limits.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            qFatal("no fixture");
        }
        return file.readAll();
    }
    QString Path(const QString& relative) const {
        return Dir_->filePath(relative);
    }
    QString Settings() const { return Path("config/settings.json"); }
    QString Limits() const {
        return Path("data/claude-limits/status-input.json");
    }
    void WriteFile(const QString& path, const QByteArray& bytes) {
        QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(bytes);
    }
    static QByteArray WithCommand(const QByteArray& command, int indent) {
        const QByteArray pad(indent, ' ');
        return "{\n" + pad + "\"model\": \"opus\",\n" + pad +
               "\"statusLine\": {\n" + pad + pad + "\"type\": \"command\",\n" +
               pad + pad + "\"command\": \"" + command + "\"\n" + pad + "},\n" +
               pad + "\"env\": {\"A\": \"1\", \"B\": \"2\"}\n}\n";
    }
    static QString CommandOf(const QByteArray& settings) {
        return QJsonDocument::fromJson(settings)
            .object()
            .value("statusLine")
            .toObject()
            .value("command")
            .toString();
    }

private slots:
    void init() { Dir_ = std::make_unique<QTemporaryDir>(); }
    void cleanup() { Dir_.reset(); }

    void TheOriginalComesBackFromTheWrapper_data() {
        QTest::addColumn<QString>("original");
        QTest::addColumn<QString>("file");
        QTest::newRow("plain") << "echo hi" << "/data/f.json";
        QTest::newRow("quotes") << "echo \"a 'b' $HOME\" `date`"
                                << "/data/f.json";
        QTest::newRow("newlines") << "printf '%s\\n' \"$x\"\necho two\n"
                                  << "/data/f.json";
        QTest::newRow("operators") << "a | b; c && d || e $(f)"
                                   << "/data/f.json";
        QTest::newRow("comment") << "jq -r .model # the model"
                                 << "/data/f.json";
        QTest::newRow("noop") << ":" << "/data/f.json";
        QTest::newRow("quote and space in the path")
            << "echo hi" << "/data/it's a dir/f.json";
        QTest::newRow("two quotes in a row in the path")
            << "echo hi" << "/data/''x/f.json";
    }
    void TheOriginalComesBackFromTheWrapper() {
        QFETCH(QString, original);
        QFETCH(QString, file);
        const QString wrapped = WrapRelay(original, file);
        QCOMPARE(UnwrapRelay(wrapped), original);
    }

    void ACommandThatIsNoWrapperIsNotUnwrapped_data() {
        QTest::addColumn<QString>("command");
        QTest::newRow("plain") << "echo hi";
        QTest::newRow("another tee") << "tee 'x' | cat";
        QTest::newRow("no exec")
            << QString(WrapRelay("echo hi", "/f")).replace("exec ", "");
        QTest::newRow("the paths differ")
            << QString(WrapRelay("echo hi", "/f"))
                   .replace("mv -f \"$t\" '/f'", "mv -f \"$t\" '/g'");
        QTest::newRow("a tail after the original")
            << WrapRelay("echo hi", "/f") + "; echo more";
        QTest::newRow("nothing inside") << WrapRelay(QString(), "/f");
    }
    void ACommandThatIsNoWrapperIsNotUnwrapped() {
        QFETCH(QString, command);
        QVERIFY(!UnwrapRelay(command));
    }

    void AnOriginalThePersonEditedInsideTheWrapperIsUnwrapped() {
        const QString wrapped = WrapRelay("echo old", Limits());
        QString edited = wrapped;
        edited.replace("echo old", "echo new | tr a-z A-Z");
        QCOMPARE(UnwrapRelay(edited), "echo new | tr a-z A-Z");
    }

    // What Claude Code does with the command is `sh -c`, the input on stdin.
    // /bin/dash is another parser of the same text, if the machine has it.
    static QStringList Shells() { return {"/bin/sh", "/bin/dash"}; }
    static void ShellRows() {
        QTest::addColumn<QString>("shell");
        for (const QString& shell : Shells()) {
            QTest::newRow(qUtf8Printable(shell)) << shell;
        }
    }
    static void SkipWithout(const QString& shell) {
        if (!QFileInfo::exists(shell)) {
            QSKIP("the shell is not on this machine");
        }
    }
    QStringList Temporaries() const {
        return QDir(Path("data/claude-limits")).entryList({"*.tmp.*"});
    }

    void TheOriginalGetsTheInputAndItsOutputAndCodeAreKept_data() {
        ShellRows();
    }
    void TheOriginalGetsTheInputAndItsOutputAndCodeAreKept() {
        QFETCH(QString, shell);
        SkipWithout(shell);
        QVERIFY(QDir().mkpath(Path("data/claude-limits")));
        const QByteArray input = Recorded();
        const Ran ran =
            RunShell(WrapRelay("cat; (exit 3)", Limits()), input, shell);
        QCOMPARE(ran.Out, input);
        QCOMPARE(ran.Code, 3);
        QVERIFY(!ran.Crashed);
        QCOMPARE(ReadAll(Limits()), input);
        QCOMPARE(Temporaries(), QStringList());
    }

    // The original never reads, and the input is far over the buffer of a pipe:
    // the file is whole all the same.
    void AnOriginalThatDoesNotReadStdinStillLeavesTheWholeFile_data() {
        ShellRows();
    }
    void AnOriginalThatDoesNotReadStdinStillLeavesTheWholeFile() {
        QFETCH(QString, shell);
        SkipWithout(shell);
        QVERIFY(QDir().mkpath(Path("data/claude-limits")));
        const QByteArray input = Recorded() + QByteArray(2 << 20, '\n');
        const Ran ran = RunShell(WrapRelay("echo hi", Limits()), input, shell);
        QCOMPARE(ran.Out, "hi\n");
        QCOMPARE(ran.Code, 0);
        QCOMPARE(ReadAll(Limits()).size(), input.size());
        QCOMPARE(Temporaries(), QStringList());
    }

    void WithoutTheDirectoryTheOriginalStillGetsTheInput_data() {
        QTest::addColumn<QString>("shell");
        QTest::addColumn<bool>("exists");
        for (const QString& shell : Shells()) {
            QTest::newRow(qUtf8Printable(shell + " no directory"))
                << shell << false;
            QTest::newRow(qUtf8Printable(shell + " a directory nobody writes"))
                << shell << true;
        }
    }
    void WithoutTheDirectoryTheOriginalStillGetsTheInput() {
        QFETCH(QString, shell);
        QFETCH(bool, exists);
        SkipWithout(shell);
        const QString directory = Path("data/claude-limits");
        if (exists) {
            QVERIFY(QDir().mkpath(directory));
            QVERIFY(QFile::setPermissions(directory,
                                          QFile::ReadOwner | QFile::ExeOwner));
        }
        const QByteArray input = Recorded();
        const Ran ran =
            RunShell(WrapRelay("cat; (exit 4)", Limits()), input, shell);
        QFile::setPermissions(
            directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QCOMPARE(ran.Out, input);
        QCOMPARE(ran.Code, 4);
        QVERIFY(!QFileInfo::exists(Limits()));
        QCOMPARE(Temporaries(), QStringList());
    }

    // A status line run that Claude Code cancels is a TERM to the pid of the
    // shell it started: that pid must be the original, which `exec` gives it.
    void ATermToTheShellKillsTheOriginal_data() { ShellRows(); }
    void ATermToTheShellKillsTheOriginal() {
        QFETCH(QString, shell);
        SkipWithout(shell);
        QVERIFY(QDir().mkpath(Path("data/claude-limits")));
        const QString pidFile = Path("original.pid");
        // `$$` of a subshell is the pid of the shell around it: a shell of its
        // own tells the pid of what runs the original.
        const QString original =
            QStringLiteral("exec /bin/sh -c 'echo $$ >\"%1\"; exec sleep 60'")
                .arg(pidFile);
        QProcess process;
        process.start(shell, {"-c", WrapRelay(original, Limits())});
        QVERIFY(process.waitForStarted(TIMEOUT_MS));
        process.write(Recorded());
        process.closeWriteChannel();
        QTRY_VERIFY_WITH_TIMEOUT(ReadAll(pidFile).endsWith('\n'), TIMEOUT_MS);
        const qint64 pid = process.processId();
        QCOMPARE(ReadAll(pidFile).trimmed().toLongLong(), pid);
        // The file is there before the original runs, and no temporary is.
        QCOMPARE(ReadAll(Limits()), Recorded());
        QCOMPARE(Temporaries(), QStringList());
        process.terminate();
        QVERIFY(process.waitForFinished(TIMEOUT_MS));
        // The original had the shell's pid, so TERM ended the original itself.
        QCOMPARE(process.exitStatus(), QProcess::CrashExit);
    }

    // An open quote or a trailing backslash is the original's own trouble: the
    // wrapper does not break, and the text is not refused.
    void AnOriginalTheShellCannotParseStillRunsAndIsNotRefused_data() {
        QTest::addColumn<QByteArray>("command");
        QTest::newRow("open quote") << QByteArray("echo 'hi");
        QTest::newRow("trailing backslash") << QByteArray("echo hi \\\\");
    }
    void AnOriginalTheShellCannotParseStillRunsAndIsNotRefused() {
        QFETCH(QByteArray, command);
        const QByteArray before = WithCommand(command, 2);
        WriteFile(Settings(), before);
        const auto result = TurnRelayOn(Settings(), Limits());
        QVERIFY2(result.has_value(), Why(result).constData());
        const QString wrapped = CommandOf(ReadAll(Settings()));
        QVERIFY(UnwrapRelay(wrapped));
        QVERIFY(QDir().mkpath(Path("data/claude-limits")));
        const Ran ran = RunShell(wrapped, Recorded());
        QVERIFY(!ran.Crashed);
        QCOMPARE(ReadAll(Limits()), Recorded());
        QVERIFY(TurnRelayOff(Settings(), Limits()));
        QCOMPARE(ReadAll(Settings()), before);
    }

    void OnlyTheCommandChangesAndOffGivesTheBytesBack_data() {
        QTest::addColumn<int>("indent");
        QTest::newRow("2 spaces") << 2;
        QTest::newRow("4 spaces") << 4;
    }
    void OnlyTheCommandChangesAndOffGivesTheBytesBack() {
        QFETCH(int, indent);
        const QByteArray before =
            WithCommand("echo \\\"hi\\\" | tr a b", indent);
        WriteFile(Settings(), before);
        const auto on = TurnRelayOn(Settings(), Limits());
        QVERIFY2(on.has_value(), Why(on).constData());
        QCOMPARE(*on, (RelayState{.On = true, .HasCommand = true}));
        const QByteArray after = ReadAll(Settings());
        // The bytes before and after the command are the file as it was.
        const qsizetype from = before.indexOf("\"command\": \"") + 12;
        const qsizetype tail = before.size() - before.indexOf("\"\n", from);
        QCOMPARE(after.left(from), before.left(from));
        QCOMPARE(after.right(tail), before.right(tail));
        QCOMPARE(UnwrapRelay(CommandOf(after)), "echo \"hi\" | tr a b");
        QCOMPARE(QFileInfo(Limits()).absolutePath(),
                 Path("data/claude-limits"));
        QCOMPARE(QFileInfo(Path("data/claude-limits")).permissions() &
                     (QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                      QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
                      QFile::ReadOther | QFile::WriteOther | QFile::ExeOther),
                 QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const auto status = RelayStatus(Settings(), Limits());
        QCOMPARE(*status, *on);

        WriteFile(Limits(), Recorded());
        const auto off = TurnRelayOff(Settings(), Limits());
        QVERIFY2(off.has_value(), Why(off).constData());
        QCOMPARE(*off, (RelayState{.On = false, .HasCommand = true}));
        QCOMPARE(ReadAll(Settings()), before);
        QVERIFY(!QFileInfo::exists(Limits()));
    }

    void TurningOnTwiceChangesNothingAndAnotherPathIsRewritten() {
        const QByteArray before = WithCommand("echo hi", 2);
        WriteFile(Settings(), before);
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        const QByteArray once = ReadAll(Settings());
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        QCOMPARE(ReadAll(Settings()), once);
        QVERIFY(TurnRelayOn(Settings(), Path("other/f.json")));
        QCOMPARE(CommandOf(ReadAll(Settings())),
                 WrapRelay("echo hi", Path("other/f.json")));
    }

    void TheOriginalThePersonEditedInsideComesBackOnOff() {
        WriteFile(Settings(), WithCommand("echo old", 2));
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        QByteArray text = ReadAll(Settings());
        text.replace("echo old", "echo edited");
        WriteFile(Settings(), text);
        QVERIFY(TurnRelayOff(Settings(), Limits()));
        QCOMPARE(CommandOf(ReadAll(Settings())), "echo edited");
    }

    void ACommandChangedAfterTurnOnIsOffAndWrappedAgain() {
        WriteFile(Settings(), WithCommand("echo old", 2));
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        // The person replaces the whole command.
        WriteFile(Settings(), WithCommand("echo mine", 2));
        QCOMPARE(*RelayStatus(Settings(), Limits()),
                 (RelayState{.On = false, .HasCommand = true}));
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        QCOMPARE(UnwrapRelay(CommandOf(ReadAll(Settings()))), "echo mine");
    }

    void NoStatusLineIsMadeAndRemoved_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::newRow("keys")
            << QByteArray("{\n  \"model\": \"opus\",\n  \"env\": {}\n}\n");
        QTest::newRow("one line") << QByteArray("{\"model\": \"opus\"}\n");
        QTest::newRow("tabs") << QByteArray("{\n\t\"model\": \"opus\"\n}\n");
        QTest::newRow("4 spaces")
            << QByteArray("{\n    \"model\": \"opus\"\n}\n");
        QTest::newRow("empty object") << QByteArray("{}\n");
    }
    void NoStatusLineIsMadeAndRemoved() {
        QFETCH(QByteArray, before);
        WriteFile(Settings(), before);
        const auto on = TurnRelayOn(Settings(), Limits());
        QVERIFY2(on.has_value(), Why(on).constData());
        QCOMPARE(*on, (RelayState{.On = true, .HasCommand = false}));
        const QJsonObject made =
            QJsonDocument::fromJson(ReadAll(Settings())).object();
        QCOMPARE(UnwrapRelay(CommandOf(ReadAll(Settings()))), ":");
        QCOMPARE(made.value("model").toString(),
                 before.contains("opus") ? "opus" : "");
        QCOMPARE(made.value("statusLine").toObject().value("type").toString(),
                 "command");
        const auto off = TurnRelayOff(Settings(), Limits());
        QVERIFY2(off.has_value(), Why(off).constData());
        QCOMPARE(*off, (RelayState{.On = false, .HasCommand = false}));
        QCOMPARE(ReadAll(Settings()), before);
    }

    void TheKeyTakesTheIndentOfTheFile_data() {
        QTest::addColumn<QByteArray>("before");
        QTest::addColumn<QByteArray>("start");
        QTest::newRow("4 spaces")
            << QByteArray("{\n    \"model\": \"opus\"\n}\n")
            << QByteArray("{\n    \"statusLine\"");
        QTest::newRow("tabs") << QByteArray("{\n\t\"model\": \"opus\"\n}\n")
                              << QByteArray("{\n\t\"statusLine\"");
        QTest::newRow("empty object")
            << QByteArray("{}\n") << QByteArray("{\n  \"statusLine\"");
    }
    void TheKeyTakesTheIndentOfTheFile() {
        QFETCH(QByteArray, before);
        QFETCH(QByteArray, start);
        WriteFile(Settings(), before);
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        QVERIFY2(ReadAll(Settings()).startsWith(start),
                 ReadAll(Settings()).constData());
    }

    void TurningOffWithNoWrapperStillDeletesTheInputFile() {
        // The person took the wrapper off by hand; the input stays stale.
        WriteFile(Settings(), WithCommand("echo hi", 2));
        WriteFile(Limits(), Recorded());
        // A run stopped by TERM in the middle of `cat` leaves its temporary.
        WriteFile(Limits() + ".tmp.4242", "{\"half");
        const auto off = TurnRelayOff(Settings(), Limits());
        QVERIFY2(off.has_value(), Why(off).constData());
        QCOMPARE(*off, (RelayState{.On = false, .HasCommand = true}));
        QVERIFY(!QFileInfo::exists(Limits()));
        QCOMPARE(Temporaries(), QStringList());
        QVERIFY(!off->Changed);
        // And with no settings.json at all.
        QVERIFY(QFile::remove(Settings()));
        WriteFile(Limits(), Recorded());
        QVERIFY(TurnRelayOff(Settings(), Limits()));
        QVERIFY(!QFileInfo::exists(Limits()));
    }

    void AWrapperOfAnotherDataDirectoryIsNotOnAndTurnOnRewritesIt() {
        WriteFile(Settings(), WithCommand("echo hi", 2));
        QVERIFY(TurnRelayOn(Settings(), Path("other/f.json")));
        QCOMPARE(*RelayStatus(Settings(), Limits()),
                 (RelayState{.On = false, .HasCommand = true}));
        const auto on = TurnRelayOn(Settings(), Limits());
        QVERIFY2(on.has_value(), Why(on).constData());
        QVERIFY(on->Changed);
        QCOMPARE(ParseRelay(CommandOf(ReadAll(Settings())))->File, Limits());
        QCOMPARE(*RelayStatus(Settings(), Limits()),
                 (RelayState{.On = true, .HasCommand = true}));
        // The same path again edits nothing.
        const auto again = TurnRelayOn(Settings(), Limits());
        QVERIFY(again && !again->Changed);
    }

    void ABrokenSymlinkIsRefusedAndStaysALink() {
        QVERIFY(QDir().mkpath(Path("config")));
        QVERIFY(QFile::link(Path("dotfiles/missing.json"), Settings()));
        for (const auto& result : {TurnRelayOn(Settings(), Limits()),
                                   TurnRelayOff(Settings(), Limits()),
                                   RelayStatus(Settings(), Limits())}) {
            QVERIFY(!result);
            QVERIFY2(result.error().Message.contains(Settings()),
                     Why(result).constData());
        }
        QVERIFY(QFileInfo(Settings()).isSymLink());
        QVERIFY(!QFileInfo::exists(Path("dotfiles")));
        QVERIFY(!QFileInfo::exists(Path("data")));
    }

    void AMissingFileIsMadeWithMode0600() {
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        QCOMPARE(Mode(Settings()), QFile::ReadOwner | QFile::WriteOwner);
        QCOMPARE(UnwrapRelay(CommandOf(ReadAll(Settings()))), ":");
        QVERIFY(TurnRelayOff(Settings(), Limits()));
        QVERIFY(
            QJsonDocument::fromJson(ReadAll(Settings())).object().isEmpty());
    }

    void AFileThatDoesNotParseIsNotTouched() {
        const QByteArray broken = "{\n  \"model\": \"opus\",\n";
        WriteFile(Settings(), broken);
        for (const auto& result : {TurnRelayOn(Settings(), Limits()),
                                   TurnRelayOff(Settings(), Limits()),
                                   RelayStatus(Settings(), Limits())}) {
            QVERIFY(!result);
            QVERIFY2(result.error().Message.contains(Settings()) &&
                         result.error().Message.contains("not valid JSON"),
                     Why(result).constData());
        }
        QCOMPARE(ReadAll(Settings()), broken);
    }

    void AStatusLineThatIsNoCommandIsRefused() {
        const QByteArray before =
            "{\n  \"statusLine\": {\"type\": \"static\", \"text\": \"x\"}\n}\n";
        WriteFile(Settings(), before);
        const auto result = TurnRelayOn(Settings(), Limits());
        QVERIFY(!result);
        QVERIFY2(result.error().Message.contains("is not a command"),
                 Why(result).constData());
        QCOMPARE(ReadAll(Settings()), before);
    }

    void ACommandWrittenWithEscapesTheEditCannotMatchIsLeftToThePerson() {
        const QByteArray before =
            "{\n  \"statusLine\": {\"type\": \"command\", \"command\": "
            "\"echo \\u0068i\"}\n}\n";
        WriteFile(Settings(), before);
        const auto result = TurnRelayOn(Settings(), Limits());
        QVERIFY(!result);
        QVERIFY2(result.error().Message.contains("by hand"),
                 Why(result).constData());
        QCOMPARE(ReadAll(Settings()), before);
    }

    void ASymlinkStaysALinkAndItsTargetChanges() {
        const QString target = Path("dotfiles/settings.json");
        const QByteArray before = WithCommand("echo hi", 2);
        WriteFile(target, before);
        QVERIFY(QDir().mkpath(Path("config")));
        QVERIFY(QFile::link(target, Settings()));
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        QVERIFY(QFileInfo(Settings()).isSymLink());
        QVERIFY(UnwrapRelay(CommandOf(ReadAll(target))));
        QVERIFY(TurnRelayOff(Settings(), Limits()));
        QVERIFY(QFileInfo(Settings()).isSymLink());
        QCOMPARE(ReadAll(target), before);
    }

    void TheModeOfTheFileIsKept() {
        WriteFile(Settings(), WithCommand("echo hi", 2));
        const QFile::Permissions mode =
            QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup;
        QVERIFY(QFile::setPermissions(Settings(), mode));
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        QCOMPARE(Mode(Settings()), mode);
    }

    void AFileChangedBetweenTheReadAndTheWriteIsRefused() {
        WriteFile(Settings(), WithCommand("echo hi", 2));
        QByteArray changed;
        const auto result = TurnRelayOn(Settings(), Limits(), [&] {
            changed = ReadAll(Settings());
            changed.replace("opus", "sonnet");
            WriteFile(Settings(), changed);
        });
        QVERIFY(!result);
        QVERIFY2(result.error().Message.contains(
                     "changed while roost was editing it"),
                 Why(result).constData());
        QCOMPARE(ReadAll(Settings()), changed);
    }

    void AFileMadeBetweenTheReadAndTheWriteIsRefused() {
        const auto result = TurnRelayOn(Settings(), Limits(), [&] {
            WriteFile(Settings(), "{\"model\": \"x\"}");
        });
        QVERIFY(!result);
        QCOMPARE(ReadAll(Settings()), "{\"model\": \"x\"}");
    }

    void TheStatusIsReadFromTheFileEveryTime() {
        QCOMPARE(*RelayStatus(Settings(), Limits()),
                 (RelayState{.On = false, .HasCommand = false}));
        WriteFile(Settings(), WithCommand("echo hi", 2));
        QCOMPARE(*RelayStatus(Settings(), Limits()),
                 (RelayState{.On = false, .HasCommand = true}));
        QVERIFY(TurnRelayOn(Settings(), Limits()));
        QCOMPARE(*RelayStatus(Settings(), Limits()),
                 (RelayState{.On = true, .HasCommand = true}));
    }

private:
    std::unique_ptr<QTemporaryDir> Dir_;
};

QTEST_GUILESS_MAIN(ClaudeStatusRelayTest)
#include "claude_status_relay_test.moc"
