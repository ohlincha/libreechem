// LibreCycler's window with the instrument menu: files only at the start, a simulated cell and a simulated cycler, the
// choice locked while they run.
#include "app/instrumentmenu.h"
#include "cycler/cyclerwindow.h"

#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest>

class CyclerWindowTest : public QObject {
    Q_OBJECT
    static InstrumentMenu *menu(CyclerWindow &w) { return static_cast<InstrumentMenu *>(w.findChild<QComboBox *>("instrumentMenu")); }
    static QPushButton *button(QWidget &w, const QString &name) { return w.findChild<QPushButton *>(name); }

    QTemporaryDir home_;

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QVERIFY(home_.isValid());   // the runs are saved under Documents: not in the user's
        qputenv("HOME", home_.path().toUtf8());
        qputenv("XDG_CONFIG_HOME", home_.path().toUtf8());
        QCoreApplication::setOrganizationName("LibreCyclerTest");
        QSettings().clear();
        qputenv("LIBRECYCLER_SIM_SPEED", "0");
        qunsetenv("LIBRECYCLER_BTSDIR");
    }
    void filesOnlyAtTheStart() {
        CyclerWindow w;
        w.show();
        if (!menu(w)->filesOnly()) QSKIP("a BTS folder on this PC: preselected");
        QVERIFY(!button(w, "measure")->isEnabled());
        QVERIFY(!w.findChild<QComboBox *>("simKind")->isVisible());
    }
    void simulatedCell() {
        CyclerWindow w;
        w.show();
        menu(w)->choose(InstrumentMenu::simulatorKey());
        QVERIFY(button(w, "measure")->isEnabled());
        button(w, "measure")->click();
        QVERIFY(!menu(w)->isEnabled());
        menu(w)->choose(InstrumentMenu::filesKey());
        QVERIFY(menu(w)->simulator());
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 60000);
        QCOMPARE(w.findChild<QTabWidget *>("runTabs")->count(), 2);   // the overview and the run
        menu(w)->choose(InstrumentMenu::filesKey());
        QVERIFY(!button(w, "measure")->isEnabled());
        QCOMPARE(w.findChild<QTabWidget *>("runTabs")->count(), 2);   // the data stay
    }
    void simulatedCycler() {
        CyclerWindow w;
        w.show();
        menu(w)->choose(InstrumentMenu::simulatorKey());
        auto *kind = w.findChild<QComboBox *>("simKind");
        kind->setCurrentIndex(kind->findData(8));
        button(w, "measure")->click();
        QVERIFY(!menu(w)->isEnabled());
        QVERIFY(button(w, "stop")->isEnabled());
        button(w, "stop")->click();
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 10000);
        QVERIFY(menu(w)->simulator());
    }
};

QTEST_MAIN(CyclerWindowTest)
#include "test_cyclerwindow.moc"
