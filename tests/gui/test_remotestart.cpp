// The window takes commands from outside from the start, without any option: LibreEchem itself is started (no screen),
// then libreechem-cli and LibreEchem --remote ask it for its state and close it.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>

class RemoteStartTest : public QObject {
    Q_OBJECT
    // a short folder: the socket in it must fit macOS's 104 bytes
    static QString base() {
#ifdef Q_OS_UNIX
        if (QFileInfo(QStringLiteral("/tmp")).isWritable()) return QStringLiteral("/tmp");
#endif
        return QDir::tempPath();
    }
    QTemporaryDir dir_{base() + QStringLiteral("/libreechem-start-XXXXXX")};
    QProcessEnvironment env_;

    // one client call: exit code and answer
    QPair<int, QJsonObject> call(const QString &program, const QStringList &args, const QProcessEnvironment &env) {
        QProcess p;
        p.setProcessEnvironment(env);
        p.start(program, args);
        if (!p.waitForFinished(60000)) {
            p.kill();
            p.waitForFinished();
            return {-1, {}};
        }
        return {p.exitCode(), QJsonDocument::fromJson(p.readAllStandardOutput()).object()};
    }
    QPair<int, QJsonObject> call(const QString &program, const QStringList &args) { return call(program, args, env_); }
    // the window's state once it is up (exit code 2: no window)
    QPair<int, QJsonObject> waitUp(const QProcessEnvironment &env) {
        QPair<int, QJsonObject> state;
        for (int k = 0; k < 60; ++k) {
            state = call(CLI_EXE, {"--remote", "state"}, env);
            if (state.first != 2) break;
            QTest::qWait(500);
        }
        return state;
    }
    // quit through the remote control; the window must close
    void quit(QProcess &window, const QProcessEnvironment &env) {
#ifndef Q_OS_WIN   // a windowed program there: libreechem-cli is the console client
        QCOMPARE(call(LIBREECHEM_EXE, {"--remote", "quit"}, env).first, 0);
#else
        QCOMPARE(call(CLI_EXE, {"--remote", "quit"}, env).first, 0);
#endif
        if (!window.waitForFinished(20000)) {
            window.kill();
            window.waitForFinished();
            QFAIL("the window did not close on quit");
        }
    }
    static void stop(QProcess &p) {   // (that one process only)
        if (p.state() == QProcess::NotRunning) return;
        p.kill();
        p.waitForFinished();
    }

private slots:
    void initTestCase() {
        QVERIFY(dir_.isValid());
        env_ = QProcessEnvironment::systemEnvironment();
        // nothing of screenshots, demonstrations or start-up automation from the caller's environment
        for (const QString &k : env_.keys())
            if (k.startsWith("LIBREECHEM_") || k.startsWith("LIBRE_")) env_.remove(k);
        env_.insert("LIBREECHEM_REMOTE", QStringLiteral("libreechem-start-%1").arg(QCoreApplication::applicationPid()));
        env_.insert("QT_QPA_PLATFORM", "offscreen");
        env_.insert("LIBRE_SIMULATED_THERMOMETER", "1");   // no device is opened
        env_.insert("LIBREECHEM_DATA", dir_.path());
        env_.insert("XDG_CONFIG_HOME", dir_.filePath("config"));   // not the user's settings
        env_.insert("LIBREECHEM_SETTINGS", dir_.filePath("settings"));   // (in files: also on Windows and macOS)
        env_.insert("XDG_RUNTIME_DIR", dir_.path());   // the socket and its lock: this test's own (mode 0700)
        env_.insert("HOME", dir_.path());
    }

    void listensWithoutAnOption() {
        const auto none = call(CLI_EXE, {"--remote", "state"});
        QCOMPARE(none.first, 2);
        QCOMPARE(none.second.value("error").toString(), QString("No LibreEchem window is open."));

        QProcess window;
        window.setProcessEnvironment(env_);
        window.start(LIBREECHEM_EXE, {});
        QVERIFY(window.waitForStarted(20000));
        const auto state = waitUp(env_);
        if (state.first != 0) stop(window);
        QCOMPARE(state.first, 0);
        QVERIFY(state.second.value("ok").toBool());
#ifndef Q_OS_WIN
        const auto again = call(LIBREECHEM_EXE, {"--remote", "state"});
        QCOMPARE(again.first, 0);
        QVERIFY(again.second.value("ok").toBool());
#endif
        quit(window, env_);
    }

    // LIBREECHEM_SHOT set but empty: an ordinary window, which listens
    void emptyShotListens() {
        QProcessEnvironment env = env_;
        env.insert("LIBREECHEM_SHOT", QString());
        QProcess window;
        window.setProcessEnvironment(env);
        window.start(LIBREECHEM_EXE, {});
        QVERIFY(window.waitForStarted(20000));
        const auto state = waitUp(env_);
        if (state.first != 0) stop(window);
        QCOMPARE(state.first, 0);
        quit(window, env_);
    }

    // a second window is refused and leaves the first one listening: quit reaches the first one
    void secondWindowRefused() {
        QProcess first, second;
        first.setProcessEnvironment(env_);
        first.start(LIBREECHEM_EXE, {});
        QVERIFY(first.waitForStarted(20000));
        if (waitUp(env_).first != 0) {
            stop(first);
            QFAIL("the first window did not answer");
        }
        second.setProcessEnvironment(env_);
        second.setReadChannel(QProcess::StandardError);
        second.start(LIBREECHEM_EXE, {});
        QVERIFY(second.waitForStarted(20000));
        QByteArray err;
        for (int k = 0; k < 60 && !err.contains("another LibreEchem window has remote control"); ++k) {
            second.waitForReadyRead(500);
            err += second.readAllStandardError();
        }
        const bool said = err.contains("another LibreEchem window has remote control");
        const auto state = call(CLI_EXE, {"--remote", "state"});
        if (!said || state.first != 0) {
            stop(first);
            stop(second);
        }
        QVERIFY2(said, err.constData());
        QCOMPARE(state.first, 0);   // the first one still answers
        quit(first, env_);
        QCOMPARE(second.state(), QProcess::Running);   // it was the first one that quit
        QCOMPARE(call(CLI_EXE, {"--remote", "state"}).first, 2);   // and the second one does not listen
        stop(second);
    }

#ifndef Q_OS_WIN
    // older calls opened files with --remote FILE: refused, not sent as a command
    void remoteFileRefused() {
        QProcess p;
        p.setProcessEnvironment(env_);
        p.start(LIBREECHEM_EXE, {"--remote", QString::fromLocal8Bit(__FILE__)});
        QVERIFY(p.waitForFinished(20000));
        QCOMPARE(p.exitCode(), 2);
        QVERIFY(p.readAllStandardError().contains("--remote takes a command; to open files: LibreEchem FILE"));
    }
    // a command's name is a command, also when a file of that name is in the folder
    void remoteCommandBesideAFile() {
        QFile f(dir_.filePath("state"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.close();
        QProcess p;
        p.setProcessEnvironment(env_);
        p.setWorkingDirectory(dir_.path());
        p.start(LIBREECHEM_EXE, {"--remote", "state"});
        QVERIFY(p.waitForFinished(20000));
        QVERIFY(!p.readAllStandardError().contains("--remote takes a command"));
        QVERIFY(p.readAllStandardOutput().contains("No LibreEchem window is open."));   // (none is: sent, not refused)
        f.remove();
    }
#endif
};

QTEST_GUILESS_MAIN(RemoteStartTest)
#include "test_remotestart.moc"
