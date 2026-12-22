// LibreCycler's window with the instrument menu: files only at the start, a simulated cell and a simulated cycler, the
// choice locked while they run.
#include "app/instrumentmenu.h"
#include "app/theme.h"
#include "core/cycfile.h"
#include "cycler/cyclerwindow.h"
#include "cycler/runview.h"
#include "cycler/teststore.h"

#include <QClipboard>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>

using namespace echem;

class CyclerWindowTest : public QObject {
    Q_OBJECT
    static InstrumentMenu *menu(CyclerWindow &w) { return static_cast<InstrumentMenu *>(w.findChild<QComboBox *>("instrumentMenu")); }
    static QPushButton *button(QWidget &w, const QString &name) { return w.findChild<QPushButton *>(name); }

    static QWidget *tile(CyclerWindow &w, const QString &number) {
        for (auto *t : w.findChildren<QWidget *>("channelTile"))
            for (auto *l : t->findChildren<QLabel *>())
                if (l->text() == number) return t;
        return nullptr;
    }
    static bool shows(QWidget *tile, const QString &text) {
        for (auto *l : tile->findChildren<QLabel *>())
            if (l->isVisibleTo(tile) && l->text().contains(text)) return true;
        return false;
    }
    // right-click, Name cell…, type, OK
    static void nameCell(QWidget *on, const QPoint &at, const QString &name, bool ok = true) {
        QContextMenuEvent e(QContextMenuEvent::Mouse, at, on->mapToGlobal(at));
        QApplication::sendEvent(on, &e);
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu);
        QCOMPARE(menu->actions().size(), 1);
        QCOMPARE(menu->actions().first()->text(), QStringLiteral("Name cell…"));
        QTimer::singleShot(0, qApp, [name, ok] {
            auto *d = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            QVERIFY(d);
            d->setTextValue(name);
            ok ? d->accept() : d->reject();
        });
        QAction *a = menu->actions().first();
        menu->close();
        a->trigger();
    }
    static void simulate(CyclerWindow &w, int channels, double speed) {
        w.startSimulatedCycler(channels, speed);
        QTRY_VERIFY_WITH_TIMEOUT(tile(w, "1-4") && shows(tile(w, "1-4"), "≈"), 60000);
    }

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

    // names as in BTS, the cell's name on tile, list, tab and in what is copied and exported; kept over a restart
    void cellNames() {
        QSettings().clear();
        const QString name = QStringLiteral("A-3 & <b>new</b>");
        {
            CyclerWindow w;
            w.show();
            simulate(w, 8, 36000);
            QWidget *t = tile(w, "1-4");
            QVERIFY(shows(t, "test 204") && shows(t, "cycles left") && !shows(t, "·  "));
            QVERIFY(!tile(w, "37-1-4"));   // one unit: no unit number
            nameCell(t, {5, 5}, "not kept", false);
            QVERIFY(!shows(tile(w, "1-4"), "not kept"));
            nameCell(t, {5, 5}, name);
            QVERIFY(shows(tile(w, "1-4"), name));
            QVERIFY(!shows(tile(w, "1-5"), name));
            QVERIFY(tile(w, "1-4")->toolTip().contains(name.toHtmlEscaped()) && !tile(w, "1-4")->toolTip().contains("<b>"));
            auto *list = w.findChild<QTableWidget *>("channelList");
            QCOMPARE(list->item(3, 0)->text(), "1-4 · " + name);
            QVERIFY(QRegularExpression("^\\d+-[1-4]$").match(list->item(3, 3)->text()).hasMatch());
            QVERIFY(list->item(3, 10)->text().toInt() > 0);
            QVERIFY(list->item(3, 11)->text().contains("≈"));

            button(w, "stop")->click();
            QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 10000);
            QTest::mouseDClick(tile(w, "1-4"), Qt::LeftButton);
            auto *tabs = w.findChild<QTabWidget *>("runTabs");
            QCOMPARE(tabs->count(), 2);
            QCOMPARE(tabs->tabText(1), QString("1-4 · " + name).replace("&", "&&"));
            QVERIFY(tabs->tabToolTip(1).contains("Unit 37 · channel 1-4") && tabs->tabToolTip(1).contains("Test 204"));
            auto *run = qobject_cast<RunView *>(tabs->widget(1));
            QVERIFY(run->findChild<QLabel *>("timeLeft")->text().contains("cycles left"));
            QCOMPARE(run->cell(), name);
            QVERIFY(run->aiSummary().startsWith("# Battery cycling test: " + name));
            // renamed from the tab; a long name is cut in the tab only
            const QString longName(70, 'x');
            nameCell(tabs->tabBar(), tabs->tabBar()->tabRect(1).center(), longName);
            QVERIFY(tabs->tabText(1).size() < 35 && tabs->tabText(1).startsWith("1-4 · xxx") && tabs->tabText(1).endsWith("…"));
            QVERIFY(tabs->tabToolTip(1).contains(longName));
            QCOMPARE(run->cell(), longName);
            nameCell(tabs->tabBar(), tabs->tabBar()->tabRect(1).center(), name);
        }
        CyclerWindow w;   // the next start of the program
        w.show();
        simulate(w, 8, 36000);
        QVERIFY(shows(tile(w, "1-4"), name));
        nameCell(tile(w, "1-4"), {5, 5}, "");
        QVERIFY(!shows(tile(w, "1-4"), "·"));
        button(w, "stop")->click();
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 10000);
    }

    void nameStore() {
        QSettings().clear();
        TestStore::setSimulated(false);
        const BtsTestKey a{{0xC0A80118, 1, 6}, 123}, next{{0xC0A80118, 1, 6}, 124};
        const QString id = TestStore::id(a);
        QCOMPARE(id, QStringLiteral("24-1-6-123"));
        QVERIFY(TestStore::id(BtsTestKey{a.ch, 0}).isEmpty());
        CyclerData d;   // the same test's file has the same name
        d.channel = QStringLiteral("Unit 24 · channel 1-6");
        d.testId = 123;
        QCOMPARE(TestStore::id(d), id);
        QCOMPARE(TestStore::cellName(id, "BAR-1"), QStringLiteral("BAR-1"));   // the barcode until a name is typed
        TestStore::setName(id, " My\ncell ", "BAR-1");
        QCOMPARE(TestStore::cellName(id, "BAR-1"), QStringLiteral("My cell"));
        QCOMPARE(TestStore::cellName(TestStore::id(next), ""), QString());       // a new test starts unnamed
        TestStore::setName(id, "", "BAR-1");
        QCOMPARE(TestStore::cellName(id, "BAR-1"), QString());                   // cleared, not the barcode again
        TestStore::setName(id, "BAR-1", "BAR-1");
        QCOMPARE(TestStore::cellName(id, "BAR-2"), QStringLiteral("BAR-2"));
        const CyclePlan p = planFromText("5:1:0 2:1:0 L1x50 E");
        TestStore::setPlan(id, p);
        QCOMPARE(TestStore::plan(id), p);
        QVERIFY(TestStore::plan(TestStore::id(next)).isEmpty());
        TestStore::setSimulated(true);
        QVERIFY(TestStore::id(a) != id);   // the simulator's 24-1-6 is not the unit's
        d.instrument = kSimulatedCycler;   // nor is a record of it, opened again
        QCOMPARE(TestStore::id(d), TestStore::id(a));
        TestStore::setSimulated(false);
        // a file without the test's number: another test under the same name is another cell
        CyclerData f;
        f.path = QStringLiteral("export.csv");
        f.v = {3.1, 3.2};
        const QString one = TestStore::id(f);
        f.v << 3.3;
        QVERIFY(!one.isEmpty() && TestStore::id(f) != one);
    }

    // a record opened as a file: named, copied with its whole identity, written with both
    void namedFile() {
        QSettings().clear();
        CyclerData d;
        d.channel = QStringLiteral("Unit 24 · channel 1-6");
        d.testId = 123;
        for (int c = 0; c < 6; ++c)
            for (int half = 0; half < 2; ++half)
                for (int k = 0; k <= 5; ++k) {
                    d.cycle << c + 1, d.step << half + 1, d.stepCount << 2 * c + half + 1, d.kind << (half ? CycStep::CcDischarge : CycStep::CcCharge);
                    d.t << (2 * c + half) * 3600 + 700 * k, d.stepT << 700 * k, d.v << 3.5 + (half ? -0.1 : 0.1) * k, d.i << (half ? -1e-3 : 1e-3);
                    d.qCharge << (half ? 0 : k * 2e-4), d.qDischarge << (half ? k * 2e-4 : 0), d.eCharge << 0, d.eDischarge << 0;
                }
        const QString path = home_.filePath("run.csv");
        QString error;
        QVERIFY2(writeCyclerCsv(path, d, &error), qPrintable(error));
        CyclerWindow w;
        w.show();
        w.openFiles({path});
        auto *tabs = w.findChild<QTabWidget *>("runTabs");
        QCOMPARE(tabs->tabText(1), QStringLiteral("run"));
        nameCell(tabs->tabBar(), tabs->tabBar()->tabRect(1).center(), "A-3");
        QCOMPARE(tabs->tabText(1), QStringLiteral("run · A-3"));
        auto *run = qobject_cast<RunView *>(tabs->widget(1));
        for (auto *b : run->findChildren<QPushButton *>())
            if (b->text() == "Copy result") b->click();
        QVERIFY2(QApplication::clipboard()->text().startsWith(QStringLiteral("A-3 · Unit 24 · channel 1-6 · test 123\n")),
                 qPrintable(QApplication::clipboard()->text()));
        QCOMPARE(run->exportData().barcode, QStringLiteral("A-3"));
        const QString out = home_.filePath("out.csv");
        QVERIFY(writeCyclerCsv(out, run->exportData(), &error));
        CyclerData back;
        QVERIFY(readCyclerCsv(out, &back, &error));
        QCOMPARE(back.barcode, QStringLiteral("A-3"));
        QCOMPARE(back.testId, 123);
        QCOMPARE(back.channel, d.channel);
        CyclerWindow again;
        again.show();
        again.openFiles({path});
        QCOMPARE(again.findChild<QTabWidget *>("runTabs")->tabText(1), QStringLiteral("run · A-3"));
    }

    // LIBRECYCLER_SHOTS=folder: pictures of the overview, the list and the tabs, named, in both themes
    void screenshots() {
        const QString dir = qEnvironmentVariable("LIBRECYCLER_SHOTS");
        if (dir.isEmpty()) QSKIP("LIBRECYCLER_SHOTS not set");
        for (const QString &theme : {QStringLiteral("dark"), QStringLiteral("light")}) {
            Theme::apply(qApp, theme);
            for (int channels : {8, 24}) {
                QSettings().clear();
                CyclerWindow w;
                w.show();
                w.resize(1536, 864);
                simulate(w, channels, 72000);
                const QString base = QStringLiteral("%1/%2-%3").arg(dir, theme).arg(channels);
                w.grab().save(base + "-plain.png");
                nameCell(tile(w, "1-2"), {5, 5}, "A-3");
                nameCell(tile(w, "1-3"), {5, 5}, "B-4 second batch, a very long name");
                nameCell(tile(w, "1-5"), {5, 5}, "C-12");
                QTest::qWait(2500);
                w.grab().save(base + "-named.png");
                button(w, "listToggle")->click();
                QTest::qWait(300);
                w.grab().save(base + "-list.png");
                button(w, "listToggle")->click();
                for (const char *n : {"1-2", "1-3", "1-4"}) {
                    w.findChild<QTabWidget *>("runTabs")->setCurrentIndex(0);
                    QTest::mouseDClick(tile(w, n), Qt::LeftButton);
                }
                QTest::qWait(1200);
                w.grab().save(base + "-tabs.png");
                button(w, "stop")->click();
                QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 10000);
            }
        }
    }
};

QTEST_MAIN(CyclerWindowTest)
#include "test_cyclerwindow.moc"
