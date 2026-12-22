// LibreCycler's window with the instrument menu: files only at the start, a simulated cell and a simulated cycler, the
// choice locked while they run.
#include "app/instrumentmenu.h"
#include "app/theme.h"
#include "core/btslive.h"
#include "core/cycfile.h"
#include "core/cycleplan.h"
#include "cycler/cyclerwindow.h"
#include "cycler/livedialog.h"
#include "cycler/runview.h"
#include "cycler/teststore.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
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
#include <QHeaderView>
#include <QScrollArea>
#include <QScrollBar>
#include <QTreeWidget>
#include <QtTest>
#include <cmath>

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

    // a test of n cycles, numbered from first: rest, constant-current charge, rest, discharge
    static CyclerData cycled(int first, int n) {
        CyclerData d;
        d.activeMassG = 0.123456;
        double t = 0;
        int count = 0;
        const auto rec = [&](int c, int step, CycStep k, double st, double v, double i, double qc, double qd) {
            d.cycle << c, d.step << step, d.stepCount << count, d.kind << k, d.t << t + st, d.stepT << st, d.v << v, d.i << i;
            d.qCharge << qc, d.qDischarge << qd, d.eCharge << qc * 3.7, d.eDischarge << qd * 3.5;
        };
        for (int c = first; c < first + n; ++c) {
            const double q = 1.234e-3 * (1 - 0.001 * (c - first) + 0.0004 * std::sin(3.0 * c)), hours = q / 6e-5;
            for (int step = 1; step <= 4; ++step) {
                ++count;
                const bool ch = step == 2, dis = step == 4;
                const double length = ch || dis ? hours * 3600 : 600;
                for (int k = 0; k <= 12; ++k) {
                    const double f = k / 12.0;
                    rec(c, step, ch ? CycStep::CcCharge : dis ? CycStep::CcDischarge : CycStep::Rest, length * f,
                        ch ? 3.4 + 0.8 * std::pow(f, 1.4) : dis ? 4.1 - 1.1 * std::pow(f, 1.4) : step == 1 ? 3.0 : 4.15,
                        ch ? 6e-5 : dis ? -6e-5 : 0, ch ? q * f / 0.995 : 0, dis ? q * f : 0);
                }
                t += length;
            }
        }
        return d;
    }

    // the laptop's screen is 1536x864; the desktop's bars, the title and the frame take their part of it
    static constexpr int kWidth = 1520, kHeight = 790;
    static void fits(CyclerWindow &w, const QString &what) {
        QCoreApplication::processEvents();
        const QSize least = w.minimumSizeHint();
        QVERIFY2(least.width() <= kWidth && least.height() <= kHeight,
                 qPrintable(QStringLiteral("%1 needs %2x%3").arg(what).arg(least.width()).arg(least.height())));
        w.resize(kWidth, kHeight);
        QCoreApplication::processEvents();
        QCOMPARE(w.size(), QSize(kWidth, kHeight));
        for (int k = 0; k < 3; ++k) QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);   // a live run's new texts
        // the right panel's fields one under the other, not over each other
        for (auto *f : w.findChild<QWidget *>("sidePanel")->findChildren<QWidget *>()) {
            if (!f->isVisible() || !(qobject_cast<QAbstractSpinBox *>(f) || qobject_cast<QComboBox *>(f))) continue;
            for (auto *o : f->parentWidget()->findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
                if (o != f && o->isVisible() && o->geometry().intersects(f->geometry()))
                    QFAIL(qPrintable(QStringLiteral("%1: fields of the right panel over each other").arg(what)));
            QVERIFY2(f->parentWidget()->rect().contains(f->geometry()), qPrintable(what + ": a field of the right panel is cut"));
        }
        // no text cut: labels, buttons, fields and the plot tabs as wide as what they say
        for (auto *c : w.findChildren<QWidget *>()) {
            if (!c->isVisible()) continue;
            if (c->parentWidget()->objectName() != "qt_scrollarea_viewport" && c->height() < c->minimumHeight())
                QFAIL(qPrintable(QStringLiteral("%1: %2 squeezed").arg(what, c->metaObject()->className())));
            const auto *l = qobject_cast<QLabel *>(c);
            const bool text = (l && !l->wordWrap() && !l->text().isEmpty() && l->sizePolicy().horizontalPolicy() != QSizePolicy::Ignored) ||
                              qobject_cast<QAbstractButton *>(c);
            if (const auto *e = qobject_cast<QLineEdit *>(c); e && !e->isReadOnly() && e->fontMetrics().horizontalAdvance(e->text()) + 4 > e->width())
                QFAIL(qPrintable(QStringLiteral("%1: the field \"%2\" is %3 wide").arg(what, e->text()).arg(e->width())));
            if (text && c->width() < c->sizeHint().width() && c->objectName() != "qt_toolbar_ext_button" && !c->objectName().startsWith("Scroll"))
                QFAIL(qPrintable(QStringLiteral("%1: %2 \"%3\" is %4 wide, needs %5").arg(what, c->metaObject()->className(),
                                 c->property("text").toString()).arg(c->width()).arg(c->sizeHint().width())));
        }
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

    void fitsTheScreen_data() {
        QTest::addColumn<QString>("theme");
        QTest::newRow("dark") << "dark";
        QTest::newRow("light") << "light";
    }
    void fitsTheScreen() {
        QFETCH(QString, theme);
        QSettings().clear();
        Theme::apply(qApp, theme);
        const QString shots = qEnvironmentVariable("LIBRECYCLER_SHOTS");
        const auto shot = [&](CyclerWindow &w, const QString &name) {
            if (!shots.isEmpty()) QVERIFY(w.grab().save(QStringLiteral("%1/%2-%3.png").arg(shots, theme, name)));
        };
        QTemporaryDir dir;
        QString error;
        // long texts: a long file name, four-figure cycle numbers
        const QString path = dir.filePath("long-name-of-a-test-with-many-cycles-and-a-cell.csv");
        QVERIFY2(writeCyclerCsv(path, cycled(1501, 60), &error), qPrintable(error));
        CyclerWindow w;
        w.show();
        fits(w, "overview");
        menu(w)->choose(InstrumentMenu::simulatorKey());
        for (int k = 0; k < 2; ++k) {
            w.findChild<QComboBox *>("simKind")->setCurrentIndex(k);
            fits(w, "simulator settings");
        }
        const auto everyTab = [&](const QString &name) {
            auto *run = qobject_cast<RunView *>(w.findChild<QTabWidget *>("runTabs")->currentWidget());
            QVERIFY(run);
            auto *views = run->findChild<QTabBar *>("runPlots");
            QVector<QRect> first;
            for (int k = 0; k < views->count(); ++k) {
                views->setCurrentIndex(k);
                fits(w, name + ", " + views->tabText(k));
                if (QTest::currentTestFailed()) return;
                QVERIFY2(views->width() >= views->sizeHint().width(), qPrintable(name + ": the plot tabs are cut"));
                // no column of the table of cycles under its scroll bar, no quantity's name cut
                auto *tree = run->findChild<QTreeWidget *>("cycleTree");
                QCOMPARE(tree->header()->length(), tree->viewport()->width());
                for (auto at = tree->indexAt({2, 2}); at.isValid(); at = tree->indexBelow(at))
                    for (int col = 0; col < tree->columnCount(); ++col)
                        if (tree->visualRect(at).top() < tree->viewport()->height() && !tree->isColumnHidden(col) &&
                            tree->sizeHintForIndex(at.siblingAtColumn(col)).width() > tree->visualRect(at.siblingAtColumn(col)).width())
                            QFAIL(qPrintable(QStringLiteral("%1: \"%2\" is cut").arg(name, at.siblingAtColumn(col).data().toString())));
                auto *values = run->findChild<QTableWidget *>();
                for (int r = 0; r < values->rowCount(); ++r)
                    QVERIFY2(values->sizeHintForIndex(values->model()->index(r, 0)).width() <= values->columnWidth(0),
                             qPrintable(name + ": " + values->item(r, 0)->text()));
                // the row under the plot stays where it is
                QVector<QRect> row;
                for (auto *c : run->findChild<QWidget *>("runSettings")->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) row << QRect(c->mapTo(&w, QPoint()), c->size());
                if (first.isEmpty()) first = row;
                QCOMPARE(row, first);
                QTest::qWait(shots.isEmpty() ? 0 : 200);
                shot(w, QStringLiteral("%1-%2").arg(name).arg(k + 1));
            }
        };
        w.openFiles({path});
        everyTab("file");
        if (QTest::currentTestFailed()) return;
        w.findChild<QComboBox *>("simKind")->setCurrentIndex(0);
        button(w, "measure")->click();
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 60000);
        everyTab("cell");
        if (QTest::currentTestFailed()) return;
        simulate(w, 24, 72000);
        fits(w, "24 channels");
        if (QTest::currentTestFailed()) return;
        shot(w, "overview");
        button(w, "listToggle")->click();
        fits(w, "channel list");
        if (QTest::currentTestFailed()) return;
        shot(w, "list");
        button(w, "listToggle")->click();
        QTest::mouseDClick(tile(w, "1-4"), Qt::LeftButton);
        QTest::qWait(1200);
        everyTab("live");
        button(w, "stop")->click();
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 10000);
        LiveDialog live(&w);
        live.show();
        QCoreApplication::processEvents();
        QVERIFY(live.width() <= kWidth && live.height() <= kHeight);
        if (!shots.isEmpty()) live.grab().save(QStringLiteral("%1/%2-dialog.png").arg(shots, theme));
    }

    // a running test whose schedule is not known: its tile says what to do; a stopped or protected one, one no longer
    // heard and one with a known schedule do not
    void scheduleNotKnown_data() {
        QTest::addColumn<QString>("theme");
        QTest::newRow("dark") << "dark";
        QTest::newRow("light") << "light";
    }
    // eight channels have larger text: whole at every width too
    void scheduleNotKnownEightChannels() {
        QSettings().clear();
        Theme::apply(qApp, "dark");
        BtsSimOptions o;
        o.channels = 8, o.cycles = 30;
        const QByteArray capture = simulatedBtsCapture(o);
        QFile f(home_.filePath("eight.pcapng"));
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write(capture) == capture.size());
        f.close();
        TestStore::setSimulated(false);
        TestStore::setNoPlan(TestStore::id(o.testKey(4)));
        CyclerWindow w;
        w.show();
        w.startReplay(f.fileName(), 72000);
        QTRY_VERIFY_WITH_TIMEOUT(tile(w, "1-4") && shows(tile(w, "1-4"), "no schedule in the file"), 60000);
        for (int width = 800; width < 2700; width += 15) {
            w.resize(width, kHeight);
            QCoreApplication::processEvents();
            const int hidden = w.findChild<QScrollArea *>("tileScroll")->horizontalScrollBar()->maximum();
            QVERIFY2(hidden == 0, qPrintable(QStringLiteral("%1 px at %2, tile %3").arg(hidden).arg(width).arg(tile(w, "1-4")->width())));
            auto *l = tile(w, "1-4")->findChild<QLabel *>("timeLeftMissing");
            QVERIFY2(l->fontMetrics().horizontalAdvance(l->text()) <= l->width(), qPrintable(QString::number(width)));
        }
        button(w, "stop")->click();
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 10000);
    }
    void scheduleNotKnown() {
        QFETCH(QString, theme);
        QSettings().clear();
        Theme::apply(qApp, theme);
        BtsSimOptions o;
        o.channels = 24, o.cycles = 30, o.protectionChannel = 5, o.silentChannel = 12, o.sameTestChannel = 3;
        CyclePlan plan;
        const QByteArray capture = simulatedBtsCapture(o, nullptr, &plan);
        QFile f(home_.filePath("unknown.pcapng"));
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write(capture) == capture.size());
        f.close();
        TestStore::setSimulated(false);
        CyclerData known = cycled(1, 3);   // channel 1-3; 1-2 has the same test number
        known.channel = btsChannelLabel(o.testKey(3).ch);
        known.testId = int(o.testKey(3).testId);
        TestStore::setPlan(TestStore::id(known), plan);   // as opening its .ndax does
        TestStore::setNoPlan(TestStore::id(o.testKey(4)));
        CyclerWindow w;
        w.show();
        w.resize(kWidth, kHeight);
        w.startReplay(f.fileName(), 72000);
        QTRY_VERIFY_WITH_TIMEOUT(tile(w, "1-3") && shows(tile(w, "1-3"), "cycles left") && shows(tile(w, "1-5"), "Protection") &&
                                     shows(tile(w, "2-4"), "no data"), 60000);
        const auto missing = [&](const QString &number) {
            auto *l = tile(w, number)->findChild<QLabel *>("timeLeftMissing");
            return l->isVisible() ? l->text() : QString();
        };
        const QString ask = QStringLiteral("Time left: open the .ndax file");
        for (const char *n : {"1-2", "1-6", "2-1", "3-8"}) {
            QCOMPARE(missing(n), ask);
            auto *l = tile(w, n)->findChild<QLabel *>("timeLeftMissing");
            QVERIFY(l->width() >= l->sizeHint().width());
            QVERIFY(tile(w, n)->rect().contains(QRect(l->mapTo(tile(w, n), QPoint()), l->size())));
            QCOMPARE(tile(w, n)->height(), tile(w, "1-3")->height());
        }
        // all 24 channels in view
        auto *scroll = qobject_cast<QScrollArea *>(tile(w, "1-2")->window()->findChild<QScrollArea *>("tileScroll"));
        QVERIFY(scroll);
        QVERIFY2(scroll->verticalScrollBar()->maximum() == 0, qPrintable(QStringLiteral("%1 px too high").arg(scroll->verticalScrollBar()->maximum())));
        QCOMPARE(missing("1-4"), QStringLiteral("Time left: no schedule in the file"));
        for (const char *n : {"1-1", "1-3", "1-5", "2-4"}) QCOMPARE(missing(n), QString());   // stopped, known, protected, not heard
        const QString shots = qEnvironmentVariable("LIBRECYCLER_SHOTS");
        if (!shots.isEmpty()) QVERIFY(w.grab().save(QStringLiteral("%1/%2-schedule-unknown.png").arg(shots, theme)));
        QTest::mouseDClick(tile(w, "1-2"), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(w.findChild<QLabel *>("timeLeft")->text(), ask, 5000);
        // one channel's schedule does not serve another with the same test number
        QVERIFY(shows(tile(w, "1-2"), "test 202") && shows(tile(w, "1-3"), "test 202"));
        QVERIFY(TestStore::plan(TestStore::id(o.testKey(2))).isEmpty());
        // the narrowest tiles there are
        w.findChild<QTabWidget *>("runTabs")->setCurrentIndex(0);
        for (int width = w.minimumSizeHint().width(); width < 2500; width += 15) {   // one, four and eight columns, at their narrowest
            w.resize(width, kHeight);
            QCoreApplication::processEvents();
            QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
            for (const char *n : {"1-2", "1-4"}) {
                auto *l = tile(w, n)->findChild<QLabel *>("timeLeftMissing");
                QVERIFY2(l->fontMetrics().horizontalAdvance(l->text()) <= l->width(), qPrintable(QStringLiteral("%1 at %2").arg(l->text()).arg(width)));
            }
        }
        button(w, "stop")->click();
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 10000);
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
