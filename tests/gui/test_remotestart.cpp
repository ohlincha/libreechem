// The window takes commands from outside from the start, without any option: LibreEchem itself is started (no screen),
// then libreechem-cli and LibreEchem --remote ask it for its state and close it.
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>

class RemoteStartTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    QProcessEnvironment env_;

    // one client call: exit code and answer
    QPair<int, QJsonObject> call(const QString &program, const QStringList &args) {
        QProcess p;
        p.setProcessEnvironment(env_);
        p.start(program, args);
        if (!p.waitForFinished(60000)) {
            p.kill();
            p.waitForFinished();
            return {-1, {}};
        }
        return {p.exitCode(), QJsonDocument::fromJson(p.readAllStandardOutput()).object()};
    }

private slots:
    void initTestCase() {
        env_ = QProcessEnvironment::systemEnvironment();
        env_.insert("LIBREECHEM_REMOTE", QStringLiteral("libreechem-start-%1").arg(QCoreApplication::applicationPid()));
        env_.insert("QT_QPA_PLATFORM", "offscreen");
        env_.insert("LIBRE_SIMULATED_THERMOMETER", "1");   // no device is opened
        env_.insert("LIBREECHEM_DATA", dir_.path());
        env_.insert("XDG_CONFIG_HOME", dir_.filePath("config"));   // not the user's settings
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
        QPair<int, QJsonObject> state;
        for (int k = 0; k < 60; ++k) {   // until the window is up
            state = call(CLI_EXE, {"--remote", "state"});
            if (state.first != 2) break;
            QTest::qWait(500);
        }
        QCOMPARE(state.first, 0);
        QVERIFY(state.second.value("ok").toBool());
#ifndef Q_OS_WIN   // a windowed program there: libreechem-cli is the console client
        const auto again = call(LIBREECHEM_EXE, {"--remote", "state"});
        QCOMPARE(again.first, 0);
        QVERIFY(again.second.value("ok").toBool());
        QCOMPARE(call(LIBREECHEM_EXE, {"--remote", "quit"}).first, 0);
#else
        QCOMPARE(call(CLI_EXE, {"--remote", "quit"}).first, 0);
#endif
        if (!window.waitForFinished(20000)) {
            window.kill();
            window.waitForFinished();
            QFAIL("the window did not close on quit");
        }
    }
};

QTEST_GUILESS_MAIN(RemoteStartTest)
#include "test_remotestart.moc"
