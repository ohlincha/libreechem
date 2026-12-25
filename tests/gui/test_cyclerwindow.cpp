// LibreCycler's window with the instrument menu: no instrument at the start, a simulated cell and a simulated cycler, the
// choice locked while they run.
#include "core/zipwriter.h"
#include "app/instrumentmenu.h"
#include "app/plot.h"
#include "app/theme.h"
#include "app/thermo.h"
#include "core/btslive.h"
#include "core/cycfile.h"
#include "core/cycleplan.h"
#include "cycler/cyclerwindow.h"
#include "cycler/livedialog.h"
#include "cycler/remote.h"
#include "cycler/remoteclient.h"
#include "cycler/runview.h"
#include "cycler/teststore.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QClipboard>
#include <QInputDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QHeaderView>
#include <QScrollArea>
#include <QScrollBar>
#include <QTreeWidget>
#include <QMessageBox>
#include <QTimer>
#include <QtTest>
#include "coloursof.h"
#include "app/theme.h"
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
        QTRY_VERIFY_WITH_TIMEOUT(tile(w, "1-4") && shows(tile(w, "1-4"), "Test remaining: "), 60000);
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

    // the screens are 1536x864 and 1366x768; the desktop's bars, the title and the frame take their part of them. The least
    // width stays well below: other systems' fonts are up to a tenth wider
    static constexpr int kWidth = 1520, kHeight = 790, kSmallWidth = 1366, kSmallHeight = 700, kWiderFonts = 60;
    static void fits(CyclerWindow &w, const QString &what) {
        QCoreApplication::processEvents();
        const QSize least = w.minimumSizeHint();
#ifdef Q_OS_LINUX
        const int most = kSmallWidth - kWiderFonts;
#else
        const int most = kSmallWidth;
#endif
        QVERIFY2(least.width() <= most && least.height() <= kSmallHeight,
                 qPrintable(QStringLiteral("%1 needs %2x%3").arg(what).arg(least.width()).arg(least.height())));
        fitsAt(w, what, {kSmallWidth, kSmallHeight});
        if (!QTest::currentTestFailed()) fitsAt(w, what, {kWidth, kHeight});
    }
    static void fitsAt(CyclerWindow &w, const QString &tab, const QSize &size) {
        const QString what = QStringLiteral("%1 at %2").arg(tab).arg(size.width());
        w.resize(size);
        QCoreApplication::processEvents();
        QCOMPARE(w.size(), size);
        for (int k = 0; k < 3; ++k) QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);   // a live run's new texts
        // the right panel's fields one under the other, not over each other
        for (auto *f : w.findChild<QWidget *>("sidePanel")->findChildren<QWidget *>()) {
            if (!f->isVisible() || !(qobject_cast<QAbstractSpinBox *>(f) || qobject_cast<QComboBox *>(f))) continue;
            for (auto *o : f->parentWidget()->findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
                if (o != f && o->isVisible() && o->geometry().intersects(f->geometry()))
                    QFAIL(qPrintable(QStringLiteral("%1: fields of the right panel over each other").arg(what)));
            QVERIFY2(f->parentWidget()->rect().contains(f->geometry()), qPrintable(what + ": a field of the right panel is cut"));
        }
        for (auto *b : w.findChildren<QTabBar *>("runPlots")) {   // every plot's tab in view
            if (!b->isVisible()) continue;
            int end = 0;
            for (int k = 0; k < b->count(); ++k)
                if (b->isTabVisible(k)) end = b->tabRect(k).right();
            QVERIFY2(b->tabRect(0).left() >= 0 && end < b->width(), qPrintable(QStringLiteral("%1: tabs %2 wide in %3").arg(what).arg(b->sizeHint().width()).arg(b->width())));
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
    // Settings > Appearance in the running window: every view's colours as in a window that began in that theme
    void themeInTheRunningWindow() {
        const auto open = [](CyclerWindow &w) {
            w.show();
            menu(w)->choose(InstrumentMenu::simulatorKey());
            button(w, "measure")->click();
            QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 60000);
        };
        const auto views = [](CyclerWindow &w) { return w.findChild<QTabBar *>("runPlots"); };
        Theme::apply(qApp, "light");
        QVector<QStringList> light, dark;
        {
            CyclerWindow w;
            open(w);
            QVERIFY(views(w));
            for (int v = 0; v < views(w)->count(); ++v) views(w)->setCurrentIndex(v), QTest::qWait(20), light << coloursOf(w);
        }
        Theme::apply(qApp, "dark");
        CyclerWindow w;
        open(w);
        for (int v = 0; v < views(w)->count(); ++v) views(w)->setCurrentIndex(v), QTest::qWait(20), dark << coloursOf(w);
        QVERIFY(dark.size() > 3 && dark.first() != light.first());
        for (int v = 0; v < views(w)->count(); ++v) {   // changed there and back in each view
            views(w)->setCurrentIndex(v);
            QTest::qWait(20);
            Theme::apply(qApp, "light");
            QCOMPARE(differ(coloursOf(w), light[v]), QString());
            Theme::apply(qApp, "dark");
            QCOMPARE(differ(coloursOf(w), dark[v]), QString());
        }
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
            QVERIFY(shows(t, "Test 204") && shows(t, " remaining: ") && !shows(t, "·  "));
            QVERIFY(!tile(w, "37-1-4"));   // one unit: no unit number
            nameCell(t, {5, 5}, "not kept", false);
            QVERIFY(!shows(tile(w, "1-4"), "not kept"));
            nameCell(t, {5, 5}, name);
            QVERIFY(shows(tile(w, "1-4"), name));
            QVERIFY(!shows(tile(w, "1-5"), name));
            QVERIFY(tile(w, "1-4")->toolTip().contains(name.toHtmlEscaped()) && !tile(w, "1-4")->toolTip().contains("<b>"));
            auto *list = w.findChild<QTableWidget *>("channelList");
            QCOMPARE(list->item(3, 0)->text(), "1-4 · " + name);
            QVERIFY(QRegularExpression("^\\d+, [1-4]$").match(list->item(3, 3)->text()).hasMatch());
            QVERIFY(list->item(3, 13)->text().toInt() > 0);
            QVERIFY(list->item(3, 11)->text().contains(" d"));

            button(w, "stop")->click();
            QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 10000);
            QTest::mouseDClick(tile(w, "1-4"), Qt::LeftButton);
            auto *tabs = w.findChild<QTabWidget *>("runTabs");
            QCOMPARE(tabs->count(), 2);
            QCOMPARE(tabs->tabText(1), QString("1-4 · " + name).replace("&", "&&"));
            QVERIFY(tabs->tabToolTip(1).contains("Unit 37 · channel 1-4") && tabs->tabToolTip(1).contains("Test 204"));
            auto *run = qobject_cast<RunView *>(tabs->widget(1));
            QVERIFY(run->findChild<QLabel *>("timeLeft")->text().contains(" remaining: "));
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
        for (const auto *l : tile(w, "1-4")->findChildren<QLabel *>()) QVERIFY(!l->isVisible() || !l->text().startsWith("·"));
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

    // the cycler's Excel export opens in its own tab; another workbook does not, and nothing is lost
    void excelExport() {
        auto book = [this](const QString &name, const QString &rows) {
            QFile f(home_.filePath(name));
            if (!f.open(QIODevice::WriteOnly)) return QString();
            ZipWriter z(&f);
            z.add("xl/workbook.xml", "<workbook><sheets><sheet name=\"record\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>");
            z.add("xl/_rels/workbook.xml.rels", "<Relationships><Relationship Id=\"rId1\" Target=\"worksheets/sheet1.xml\"/></Relationships>");
            z.add("xl/worksheets/sheet1.xml", ("<worksheet><sheetData>" + rows + "</sheetData></worksheet>").toUtf8());
            z.finish();
            return f.fileName();
        };
        auto row = [](int n, const QStringList &cells) {
            QString s = QStringLiteral("<row r=\"%1\">").arg(n);
            for (int c = 0; c < cells.size(); ++c) s += QStringLiteral("<c r=\"%1%2\" t=\"inlineStr\"><is><t>%3</t></is></c>").arg(QChar('A' + c)).arg(n).arg(cells[c]);
            return s + "</row>";
        };
        QString rows = row(1, {"Cycle Index", "Step Index", "Step Type", "Time", "Current(A)", "Voltage(V)", "Capacity(Ah)"});
        int n = 1;
        for (int c = 1; c <= 3; ++c)
            for (int half = 0; half < 2; ++half)
                for (int k = 0; k < 10; ++k)
                    rows += row(++n, {QString::number(c), QString::number(half + 1), half ? "CC DChg" : "CC Chg", QStringLiteral("00:%1:00").arg(k, 2, 10, QChar('0')),
                                      half ? "-0.001" : "0.001", QString::number(3.5 + 0.01 * k), QString::number(1e-3 * k / 60, 'f', 8)});
        const QString good = book("export.xlsx", rows), other = book("other.xlsx", row(1, {"Name", "Price"}) + row(2, {"a", "b"}));
        CyclerWindow w;
        w.show();
        auto *tabs = w.findChild<QTabWidget *>("runTabs");
        w.openFiles({good});
        QCOMPARE(tabs->tabText(tabs->count() - 1), QStringLiteral("export"));
        auto *run = qobject_cast<RunView *>(tabs->widget(tabs->count() - 1));
        QVERIFY(run);
        QCOMPARE(run->exportData().size(), 60);
        const int count = tabs->count();
        QString said;
        QTimer t;
        connect(&t, &QTimer::timeout, this, [&] {
            if (auto *b = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) said = b->text(), b->accept();
        });
        t.start(20);
        w.openFiles({other});
        QTest::qWait(60);
        for (auto *l : w.findChildren<QLabel *>()) said += l->text();
        QCOMPARE(tabs->count(), count);
        QVERIFY2(said.contains("no record sheet"), qPrintable(said.left(300)));
    }

    // the tab Temperature: with temperatures only; against time or per cycle; gone again with data that hold none
    void temperatures() {
        QSettings().clear();
        Theme::apply(qApp, "dark");       // the program's own font: a computer without fonts has no usable text widths
        CyclerData d = cycled(1, 12);
        QString error;
        const auto open = [&](CyclerWindow &w, const QString &name) {
            const QString path = home_.filePath(name);
            QVERIFY2(writeCyclerCsv(path, d, &error), qPrintable(error));
            w.openFiles({path});
        };
        CyclerWindow w;
        w.show();
        const auto run = [&] { return qobject_cast<RunView *>(w.findChild<QTabWidget *>("runTabs")->currentWidget()); };
        const auto offered = [&] {
            auto *v = run()->findChild<QTabBar *>("runPlots");
            return v->isTabVisible(v->count() - 1) && v->tabText(v->count() - 1) == QLatin1String("Temperature");
        };
        open(w, "none.csv");
        QVERIFY(!offered());
        d.temp.fill(-328, d.size());   // a file without a sensor
        open(w, "no-sensor.csv");
        QVERIFY(!offered());
        for (int k = 0; k < d.size(); ++k) d.temp[k] = 45 + 0.4 * std::sin(k / 40.0) + 0.1 * std::sin(k * 1.7);
        for (const char *place : {"", "room", "cell"}) {
            d.tempPlace = QString::fromLatin1(place);
            open(w, QStringLiteral("temperatures-%1.csv").arg(place));
            QVERIFY(offered());
            auto *v = run()->findChild<QTabBar *>("runPlots");
            v->setCurrentIndex(v->count() - 1);
            auto *against = run()->findChild<QComboBox *>("temperatureAgainst");
            QVERIFY(against->isVisible());
            for (int k = 0; k < 2; ++k) {
                against->setCurrentIndex(k);
                emit against->activated(k);
                fits(w, "temperature");
                if (QTest::currentTestFailed()) return;
                const auto s = run()->findChild<Plot *>()->series();
                QVERIFY(!s.isEmpty());
                QStringList names;
                for (const auto &x : s) names << x.label;
                const QString all = names.join('|');
                QCOMPARE(all.contains("At the cell"), d.tempPlace == "cell");
                QCOMPARE(all.contains("Room"), d.tempPlace == "room");
                if (k == 0) QVERIFY2(all.contains(temperatureText(temperatureMean(d.temp))), qPrintable(all));
                else QCOMPARE(s[2].pts.size(), 12);
            }
        }
        CyclerData part = run()->data();   // readings for half of the records: said, with the sensor's name
        for (int k = 0; k < part.size(); k += 2) part.temp[k] = kNaN;
        part.tempPlace = QStringLiteral("cell"), part.tempSensor = QStringLiteral("chamber");
        run()->setData(part, {});
        auto *against = run()->findChild<QComboBox *>("temperatureAgainst");
        for (int k = 0; k < 2; ++k) {
            against->setCurrentIndex(k);
            emit against->activated(k);
            QString all;
            for (const auto &x : run()->findChild<Plot *>()->series()) all += x.label + '|';
            QVERIFY2(all.contains("chamber, at the cell") && all.contains(QStringLiteral("|readings at %1 of %2 records").arg(part.size() / 2).arg(part.size())), qPrintable(all));
        }
        CyclerData bare = run()->data();   // the same run without temperatures: another view, the tab gone
        bare.temp.clear();
        run()->setData(bare, {});
        QVERIFY(!offered());
        QCOMPARE(run()->findChild<QTabBar *>("runPlots")->currentIndex(), 0);
    }

    // readings are logged while a session runs: not after Stop, after its end, or after a start that failed
    void temperatureLogEnds() {
        QTemporaryDir dir;
        CyclerWindow w;
        auto *thermo = static_cast<ThermoLabel *>(w.findChild<QLabel *>("thermometer"));
        const auto log = std::make_shared<TemperatureLog>();
        w.startSimulatedCycler(8, 100);
        thermo->setLog(log);   // as for a cycler on the network
        auto *stop = w.findChild<QPushButton *>("stop");
        QVERIFY(stop && stop->isEnabled());
        stop->click();
        QTRY_VERIFY(!thermo->logging());
        w.startSimulatedCycler(8, 0);   // as fast as possible: ends by itself
        thermo->setLog(log);
        QTRY_VERIFY_WITH_TIMEOUT(!thermo->logging(), 60000);
        LiveSession::Options o;
        o.source = LiveSession::Network;
        o.iface = QStringLiteral("no-such-interface");
        o.port = 502;
        o.recordDir = dir.path();
        QTimer::singleShot(300, qApp, [] { if (QWidget *m = QApplication::activeModalWidget()) m->close(); });
        w.startSession(o);
        QVERIFY(!thermo->logging());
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
            fits(w, name);
            for (const QSize &size : {QSize(kSmallWidth, kSmallHeight), QSize(kWidth, kHeight)}) {
            QVector<QRect> first;
            for (int k = 0; k < views->count(); ++k) {
                if (QTest::currentTestFailed()) return;
                if (!views->isTabVisible(k)) continue;   // (Temperature, without any)
                views->setCurrentIndex(k);
                fitsAt(w, name + ", " + views->tabText(k), size);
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
                auto *settings = run->findChild<QWidget *>("runSettings");
                for (auto *part : settings->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) {
                    row << QRect(part->mapTo(&w, QPoint()), part->size());
                    QVERIFY2(settings->rect().contains(part->geometry()), qPrintable(name + ": the row under the plot is cut"));
                    if (!qobject_cast<QStackedWidget *>(part))   // (the tab's own settings)
                        for (auto *c : part->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) row << QRect(c->mapTo(&w, QPoint()), c->size());
                }
                if (first.isEmpty()) first = row;
                QCOMPARE(row, first);
                QTest::qWait(shots.isEmpty() ? 0 : 200);
                shot(w, QStringLiteral("%1-%2%3").arg(name).arg(k + 1).arg(size.width() == kSmallWidth ? "-small" : ""));
            }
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

    // a running test whose schedule is not known: its tile asks for nothing, its page says "unknown"
    void scheduleNotKnown_data() {
        QTest::addColumn<QString>("theme");
        QTest::newRow("dark") << "dark";
        QTest::newRow("light") << "light";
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
        CyclerWindow w;
        w.show();
        w.resize(kWidth, kHeight);
        w.startReplay(f.fileName(), 72000);
        QTRY_VERIFY_WITH_TIMEOUT(tile(w, "1-3") && shows(tile(w, "1-3"), " remaining: ") && shows(tile(w, "1-5"), "Protection") &&
                                     shows(tile(w, "2-4"), "Not heard for"), 60000);
        for (const char *n : {"1-1", "1-2", "1-5", "3-8"})
            for (const char *unit : {" V", " mA"}) QVERIFY2(shows(tile(w, n), unit), n);
        QTRY_VERIFY(shows(tile(w, "1-2"), " mAh") && shows(tile(w, "1-2"), " mWh"));
        // the time elapsed, of the step and of the test: running, stopped, protection, not heard
        QTRY_VERIFY(shows(tile(w, "1-2"), "Step remaining: ") && shows(tile(w, "1-2"), "Step elapsed: ") && shows(tile(w, "1-2"), "Test elapsed: "));
        QTRY_VERIFY(shows(tile(w, "1-3"), "Test remaining: "));
        for (const char *n : {"1-5"}) QVERIFY2(shows(tile(w, n), "Test elapsed: ") && !shows(tile(w, n), "remaining"), n);   // protection (stopped and finished: test_btslive)
        QVERIFY(!shows(tile(w, "2-4"), "elapsed") && !shows(tile(w, "2-4"), "remaining"));
        for (const char *n : {"1-2", "1-6", "2-1", "3-8"}) {   // no schedule known: nothing is asked for on the tile
            QVERIFY(!shows(tile(w, n), "ndax") && !shows(tile(w, n), "Time remaining"));
            QCOMPARE(tile(w, n)->height(), tile(w, "1-3")->height());
        }
        // all 24 channels in view
        auto *scroll = qobject_cast<QScrollArea *>(tile(w, "1-2")->window()->findChild<QScrollArea *>("tileScroll"));
        QVERIFY(scroll);
        QVERIFY2(scroll->verticalScrollBar()->maximum() == 0, qPrintable(QStringLiteral("%1 px too high").arg(scroll->verticalScrollBar()->maximum())));
        const QString shots = qEnvironmentVariable("LIBRECYCLER_SHOTS");
        if (!shots.isEmpty()) QVERIFY(w.grab().save(QStringLiteral("%1/%2-schedule-unknown.png").arg(shots, theme)));
        QTest::mouseDClick(tile(w, "1-2"), Qt::LeftButton);
        auto *left = w.findChild<QLabel *>("timeLeft");
        QTRY_VERIFY_WITH_TIMEOUT(left->text().startsWith("Step remaining: ") && left->text().contains("\nTest elapsed: "), 5000);
        auto *total = w.findChild<QLineEdit *>("cyclesInTotal");
        QVERIFY(total->isVisible() && total->text().isEmpty());
        QTest::keyClicks(total, "30");
        QTest::keyClick(total, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(left->text().contains("Cycles remaining: "), 5000);
        qInfo().noquote() << left->text();
        QCOMPARE(TestStore::cyclesInTotal(TestStore::id(o.testKey(2))), 30);
        QCOMPARE(TestStore::cyclesInTotal(TestStore::id(o.testKey(3))), 0);
        QTRY_VERIFY(shows(tile(w, "1-2"), " remaining: "));
        for (int width : {w.minimumSizeHint().width(), 1366, 1536}) {   // nothing of it cut
            w.resize(width, kHeight);
            QCoreApplication::processEvents();
            QCoreApplication::sendPostedEvents();
            QVERIFY2(left->width() >= left->sizeHint().width() && left->height() >= left->sizeHint().height(), qPrintable(QStringLiteral("%1 px: %2").arg(width).arg(left->text())));
            QVERIFY(total->width() >= total->fontMetrics().horizontalAdvance("99999") + 8);
            if (!shots.isEmpty()) QVERIFY(w.grab().save(QStringLiteral("%1/%2-run-total-%3.png").arg(shots, theme).arg(width)));
        }
        if (!shots.isEmpty()) QVERIFY(w.grab().save(QStringLiteral("%1/%2-run-unknown.png").arg(shots, theme)));
        // one channel's schedule does not serve another with the same test number
        QVERIFY(shows(tile(w, "1-2"), " · cycle ") && shows(tile(w, "1-2"), " · step "));
        QVERIFY(shows(tile(w, "1-2"), "Test 202") && shows(tile(w, "1-3"), "Test 202"));
        QVERIFY(TestStore::plan(TestStore::id(o.testKey(2))).isEmpty());
        // the narrowest tiles there are
        w.findChild<QTabWidget *>("runTabs")->setCurrentIndex(0);
        for (int width = w.minimumSizeHint().width(); width < 2500; width += 15) {   // one, four and eight columns, at their narrowest
            w.resize(width, kHeight);
            QCoreApplication::processEvents();
            QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
            QCoreApplication::sendPostedEvents();   // (the layout after a new text)
            w.grab();
            for (const char *n : {"1-1", "1-2", "1-3", "1-5", "2-4", "3-8"})
                for (const auto *l : tile(w, n)->findChildren<QLabel *>())
                    if (l->property("cut").toBool() || (l->isVisible() && l->minimumSizeHint().width() > 0 && l->width() < l->sizeHint().width()))
                        QFAIL(qPrintable(QStringLiteral("window %1, tile %2 (%3 px): \"%4\" is cut").arg(width).arg(n).arg(tile(w, n)->width()).arg(l->text())));
        }
        button(w, "stop")->click();
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 10000);
    }

    // LIBRECYCLER_SHOTS=folder: pictures of the overview, the list and the tabs, named, in both themes
    // driven from outside: every control has a command; every command answers, wrong arguments are refused
    void driven() {
        QSettings().clear();
        qputenv("LIBRECYCLER_REMOTE", "librecycler-test-" + QByteArray::number(QCoreApplication::applicationPid()));
        CyclerWindow w;
        w.show();
        CyclerRemote &r = *w.remote();
        const auto run = [&](const QString &line) {
            QStringList a = line.split(' ', Qt::SkipEmptyParts);
            const QString c = a.takeFirst();
            return r.handle({{"cmd", c}, {"args", QJsonArray::fromStringList(a)}, {"cwd", home_.path()}});
        };
        const auto good = [&](const QString &line) {
            const QJsonObject o = run(line);
            if (!o["ok"].toBool()) qWarning().noquote() << line << QJsonDocument(o).toJson(QJsonDocument::Compact);
            return o["ok"].toBool();
        };
        const auto covered = [&] { const QStringList l = r.uncovered(); if (!l.isEmpty()) qWarning().noquote() << l.join('\n'); return l.isEmpty(); };
        QVERIFY(covered());
        for (const char *c : {"", "nonsense", "help nonsense", "page x", "close", "view Fade", "table", "save a.csv", "export a.xlsx", "copy", "zoom all", "set mass 1", "cyclerange 1 2", "channels", "channel 1-1",
                              "open", "open not-there.csv", "replay not-there.pcapng", "listen no-such-interface", "simulate 9", "simulate 8 5", "schedule rate -5", "schedule cycles 1.5", "stop", "theme pink", "points x",
                              "name 1-1 A", "cycles 1-1 5", "picture", "instrument x", "thermometer none place cell"}) {
            const QJsonObject o = *c ? run(c) : r.handle({});
            QVERIFY2(!o["ok"].toBool() && !o["error"].toString().isEmpty(), c);
        }
        for (const char *c : {"help", "help page methods", "help about", "state", "instrument Simulator", "schedule cycles 20", "tiles", "list", "tiles", "theme light", "points on", "points off", "folder", "name cell A 1", "picture w.png"}) QVERIFY2(good(c), c);
        QVERIFY(!good("picture w.png") && good("picture w.png --replace"));
        QCOMPARE(run("schedule")["cycles"].toInt(), 20);

        QVERIFY(good("simulate 8 600"));
        QVERIFY(!good("simulate 8") && !good("clear") && !good("quit"));
        const auto channel = [&](const QString &n) { for (const auto &v : run("channels")["channels"].toArray()) if (v.toObject()["channel"].toString() == n) return v.toObject(); return QJsonObject(); };
        QTRY_VERIFY_WITH_TIMEOUT(!run("channels")["channels"].toArray().isEmpty(), 20000);
        QString n;
        const auto heard = [&] {
            for (const auto &v : run("channels")["channels"].toArray()) if (v.toObject().contains("elapsed_s")) { n = v.toObject()["channel"].toString(); return true; }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(heard(), 20000);
        QVERIFY(channel(n).contains("voltage_V") && channel(n).contains("current_mA") && channel(n)["elapsed_s"].isDouble() && channel(n)["elapsed_s"].toDouble() > 0);
        QVERIFY(good("name " + n + " Cell A"));
        QCOMPARE(channel(n)["name"].toString(), QString("Cell A"));
        QVERIFY(!good("cycles " + n + " many"));
        if (run("cycles " + n + " 200")["ok"].toBool()) QCOMPARE(channel(n)["cycles_in_total"].toInt(), 200);
        QTRY_VERIFY_WITH_TIMEOUT(run("channel " + n)["ok"].toBool(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(run("table")["ok"].toBool(), 20000);
        QVERIFY(covered());
        QVERIFY(good("stop"));
        QTRY_VERIFY_WITH_TIMEOUT(!run("state")["running"].toBool(), 10000);
        for (const char *c : {"table values", "table cycles", "view Voltage", "zoom 0 1 2 4", "zoom all", "set mass 12", "set reference first", "set reference formation", "set temperature cycle", "copy",
                              "name page Cell B", "save t.csv", "save t.csv --replace", "export t.xlsx", "export t.md", "close", "page Overview", "clear"}) QVERIFY2(good(c), c);
        for (const char *f : {"t.csv", "t.xlsx", "t.md"}) QVERIFY(QFileInfo(home_.filePath(f)).size() > 100);
        QVERIFY(good("open t.csv") && good("open --join t.csv") && covered());

        // over the socket: broken JSON, a command that is too long, a second window
        QString why;
        QVERIFY2(r.listen(&why), qPrintable(why));
        CyclerWindow second;
        QVERIFY(!second.remote()->listen(&why) && !why.isEmpty());
        QLocalSocket s;
        s.connectToServer(cyclerSocketName());
        s.write("no json\n{\"cmd\":\"state\"}\n");
        QStringList got;
        QTRY_VERIFY((s.canReadLine() ? got << QString::fromUtf8(s.readLine()) : got).size() == 2);
        QVERIFY(got[0].contains("No JSON") && got[1].contains("\"ok\":true"));
        s.write(QByteArray((1 << 20) + 10, 'x'));
        QTRY_VERIFY(s.canReadLine());
        QVERIFY(s.readLine().contains("too long"));

        // nothing is changed under an open dialog
        QTimer::singleShot(200, this, [&] {
            QWidget *d = QApplication::activeModalWidget();
            got = {d ? "open" : "", run("close")["error"].toString(), run("state")["ok"].toBool() ? "yes" : "no"};
            if (d) d->close();
        });
        QMessageBox(QMessageBox::Information, "x", "x", QMessageBox::Ok, &w).exec();
        QCOMPARE(got, (QStringList{"open", "A dialog is open. Close it first.", "yes"}));
        QVERIFY(good("quit"));
        QTRY_VERIFY(!w.isVisible());
        qunsetenv("LIBRECYCLER_REMOTE");
    }

    // the dialog "Cycles in total" of the tile's menu: OK keeps the number, Cancel does not
    void cyclesDialog() {
        const QString id = QStringLiteral("cycles-dialog-test"), shots = qEnvironmentVariable("LIBRECYCLER_SHOTS");
        QWidget parent;
        for (const bool accept : {true, false}) {
            bool found = false;
            QTimer::singleShot(200, this, [&] {
                auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!d) return;
                if (auto *s = d->findChild<QAbstractSpinBox *>()) if (auto *e = s->findChild<QLineEdit *>()) found = true, e->setText(accept ? "150" : "99");
                if (!found) if (auto *e = d->findChild<QLineEdit *>()) found = true, e->setText(accept ? "150" : "99");
                if (accept && !shots.isEmpty()) d->grab().save(shots + "/cycles-dialog.png");
                accept ? d->accept() : d->reject();
            });
            QCOMPARE(TestStore::askCycles(&parent, id, "1-6, test 123"), accept);
            QVERIFY(found);
            QCOMPARE(TestStore::cyclesInTotal(id), 150);
        }
    }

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
