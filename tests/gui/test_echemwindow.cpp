// LibreEchem's window with the instrument menu: files only at the start, choosing never connects to an instrument, the
// simulator measures, and the choice is locked while it does.
#include "app/instrumentmenu.h"
#include "app/mainwindow.h"
#include "core/traffic.h"

#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

class EchemWindowTest : public QObject {
    Q_OBJECT
    QTemporaryDir dir_;
    static InstrumentMenu *menu(MainWindow &w) { return static_cast<InstrumentMenu *>(w.findChild<QComboBox *>("instrumentMenu")); }
    static QPushButton *button(QWidget &w, const QString &name) { return w.findChild<QPushButton *>(name); }

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName("LibreEchemTest");
        QSettings().clear();
        qputenv("LIBREECHEM_DATA", dir_.path().toUtf8());
        qputenv("LIBREECHEM_SIM_SPEED", "100000");
    }
    void menuItself() {
        InstrumentMenu m({{"a", "A"}, {"b", "B"}});
        QStringList calls;
        bool accept = true;
        m.chosen = [&](const QString &to, const QString &from) { calls << from + ">" + to; return accept; };
        QCOMPARE(m.itemText(0), QString("Files only"));
        QCOMPARE(m.itemText(m.count() - 1), QString("Simulator"));
        QVERIFY(m.filesOnly());
        QVERIFY(m.setDetected("a"));   // preselected: shown, never reported as a choice
        QCOMPARE(m.key(), QString("a"));
        QVERIFY(m.setDetected({}));    // gone again
        QVERIFY(m.filesOnly());
        QVERIFY(calls.isEmpty());
        accept = false;
        m.choose("b");
        QVERIFY(m.filesOnly());        // refused
        QCOMPARE(m.currentIndex(), 0);
        accept = true;
        m.choose("b");
        QCOMPARE(calls, (QStringList{"files>b", "files>b"}));
        QVERIFY(!m.setDetected("a"));  // the user's choice stays
        QCOMPARE(m.key(), QString("b"));
        m.show();
        QWheelEvent e(QPointF(5, 5), m.mapToGlobal(QPointF(5, 5)), {}, {0, -120}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&m, &e);
        QTest::keyClick(&m, Qt::Key_A);
        QCOMPARE(m.key(), QString("b"));
        QCOMPARE(m.currentData().toString(), QString("b"));
    }
    void filesOnlyAtTheStart() {
        MainWindow w;
        w.show();
        QCOMPARE(menu(w)->currentText(), QString("Files only"));
        QVERIFY(!button(w, "connectBtn")->isVisible());
        const quint64 before = echem::trafficSince(0).size();
        w.openAny({QStringLiteral(TEST_DATA "/") + QDir(TEST_DATA).entryList({"*.DTA"}, QDir::Files).value(0)});
        QTest::qWait(100);
        QCOMPARE(quint64(echem::trafficSince(0).size()), before);   // nothing connected, nothing sent
    }
    void theInstrumentNeedsConnect() {
        MainWindow w;
        w.show();
        const auto before = echem::trafficSince(0).size();
        menu(w)->choose("gamry-1010e");
        QVERIFY(button(w, "connectBtn")->isVisible());
        QCOMPARE(button(w, "connectBtn")->text(), QString("Connect"));
        QCOMPARE(echem::trafficSince(0).size(), before);
    }
    void theSimulatorMeasures() {
        MainWindow w;
        w.show();
        menu(w)->choose(InstrumentMenu::simulatorKey());
        QVERIFY(!button(w, "connectBtn")->isVisible());
        QVERIFY(menu(w)->isEnabled());
        w.startRun();
        QVERIFY(!menu(w)->isEnabled());   // locked while it measures
        menu(w)->choose(InstrumentMenu::filesKey());
        QVERIFY(menu(w)->simulator());
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 30000);   // finished
        QVERIFY(!QDir(dir_.filePath("cells")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
        menu(w)->choose(InstrumentMenu::filesKey());
        QVERIFY(menu(w)->filesOnly());
        w.startRun();                     // no instrument: nothing starts
        QVERIFY(menu(w)->isEnabled());
    }
};

QTEST_MAIN(EchemWindowTest)
#include "test_echemwindow.moc"
