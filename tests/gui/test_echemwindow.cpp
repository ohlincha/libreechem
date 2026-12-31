// LibreEchem's window with the instrument menu: no instrument at the start, choosing never connects to an instrument, the
// simulator measures, and the choice is locked while it does.
#include "app/extrapages.h"
#include "app/pages.h"
#include "app/instrumentmenu.h"
#include "app/mainwindow.h"
#include "app/theme.h"
#include "app/remote.h"
#include "core/acquire.h"
#include "app/acqviews.h"
#include "app/calibrationdialog.h"
#include "core/traffic.h"
#include "core/xytext.h"

#include <QDialog>
#include <QDoubleSpinBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QTabBar>
#include <QProgressBar>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBrowser>
#include <QRegularExpression>
#include <QTextBlock>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <QFormLayout>
#include <QListWidget>
#include "app/sispinbox.h"
#include "coloursof.h"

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
        qputenv("LIBRE_SIMULATED_THERMOMETER", "1");   // no USB device is opened
    }
    void menuItself() {
        InstrumentMenu m({{"a", "A"}, {"b", "B"}});
        QStringList calls;
        bool accept = true;
        m.chosen = [&](const QString &to, const QString &from) { calls << from + ">" + to; return accept; };
        QCOMPARE(m.count(), 2);        // instruments, nothing else
        for (const char *old : {"files", "simulator", "gone", ""}) {   // choices of older versions
            m.restore(QString::fromLatin1(old));
            QCOMPARE(m.key(), QString("a"));
        }
        QVERIFY(m.setDetected("b"));   // preselected: shown, never reported as a choice
        QCOMPARE(m.key(), QString("b"));
        QVERIFY(m.setDetected({}));    // gone again
        QCOMPARE(m.key(), QString("a"));
        QVERIFY(calls.isEmpty());
        accept = false;
        m.choose("b");
        QCOMPARE(m.key(), QString("a"));   // refused
        QCOMPARE(m.currentIndex(), 0);
        accept = true;
        m.choose("b");
        QCOMPARE(calls, (QStringList{"a>b", "a>b"}));
        QVERIFY(!m.setDetected("a"));  // the user's choice stays
        QCOMPARE(m.key(), QString("b"));
        m.show();
        QWheelEvent e(QPointF(5, 5), m.mapToGlobal(QPointF(5, 5)), {}, {0, -120}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&m, &e);
        QTest::keyClick(&m, Qt::Key_A);
        QCOMPARE(m.key(), QString("b"));
        QCOMPARE(m.currentData().toString(), QString("b"));
    }
    void filesOpenWithoutAnInstrument_data() {
        QTest::addColumn<QString>("kept");
        for (const char *k : {"", "files", "simulator", "gamry-1010e"}) QTest::newRow(*k ? k : "first start") << QString::fromLatin1(k);
    }
    void filesOpenWithoutAnInstrument() {
        QFETCH(QString, kept);
        QSettings().setValue("gui/instrument_menu", kept);   // as an older version left it
        MainWindow w;
        w.show();
        QCOMPARE(menu(w)->count(), 2);   // the instrument and the simulator
        QVERIFY(menu(w)->currentText().contains("1010E"));
        QVERIFY(!w.simulator());
        QCOMPARE(button(w, "connectBtn")->text(), QString("Connect"));
        const quint64 before = echem::trafficSince(0).size();
        w.openAny({QStringLiteral(TEST_DATA "/") + QDir(TEST_DATA).entryList({"*.DTA"}, QDir::Files).value(0)});
        QTest::qWait(100);
        QCOMPARE(quint64(echem::trafficSince(0).size()), before);   // nothing connected, nothing sent
    }
    // a text export: what it does not say is asked once, for all files together, and the page follows from the answer
    void textExportAsks() {
        auto sweep = [this](const QString &name) {
            QFile f(dir_.filePath(name));
            if (!f.open(QIODevice::WriteOnly)) return QString();
            f.write("XY\r\n\tCURVE1 (made.dta)\r\n");
            for (int k = 0; k <= 400; ++k) {
                const double e = k <= 200 ? 0.002 * k : 0.002 * (400 - k), sign = k <= 200 ? 1 : -1;
                f.write(QStringLiteral("%1\t%2\r\n").arg(e, 0, 'e', 3).arg(sign * (1e-5 + 1e-4 * std::exp(-std::pow((e - 0.2) / 0.03, 2))), 0, 'e', 3).toLatin1());
            }
            return f.fileName();
        };
        const QStringList files{sweep("a 10mV.txt"), sweep("b.txt")};
        MainWindow w;
        w.show();
        int asked = 0, rows = 0;
        QTimer t;
        connect(&t, &QTimer::timeout, this, [&] {
            auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!d) return;
            ++asked;
            const auto rates = d->findChildren<QDoubleSpinBox *>("exportRate");
            rows = int(rates.size());
            if (rows == 2) {
                QCOMPARE(rates[0]->value(), 10.0);   // suggested by the name
                QCOMPARE(rates[1]->value(), 0.0);
                rates[1]->setValue(20);
            }
            d->accept();
        });
        t.start(20);
        w.openAny(files);
        QCOMPARE(asked, 1);
        QCOMPARE(rows, 2);
        QCOMPARE(echem::xyAnswer(files[1]).scanRate, 0.02);
        w.openAny(files);
        QCOMPARE(asked, 1);   // once
        bool rate = false;
        for (auto *s : w.findChildren<QDoubleSpinBox *>()) rate |= s->isVisible() && s->specialValueText() == QStringLiteral("20 mV/s");
        QVERIFY(rate);        // on the page of voltammograms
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
    // Results offers "Temperature" for files that hold temperatures; the live plot and Set up with a thermometer only
    void temperatures() {
        const auto offered = [](MainWindow &w) {
            for (auto *t : w.findChildren<QTabWidget *>())
                for (int k = 0; k < t->count(); ++k)
                    if (t->tabText(k) == QLatin1String("Temperature")) return true;
            return false;
        };
        echem::Step s;
        s.kind = echem::Technique::Eis;
        s.tempC = 60;
        QVector<echem::Point> pts;
        for (int k = 0; k < 41; ++k) {
            echem::Point p;
            p.t = 10 * k, p.f = std::pow(10, 5 - k / 10.0);
            p.z = 20.0 + 1.0 / (1.0 / 100 + std::complex<double>(0, 2 * M_PI * p.f * 1e-5));
            pts << p;
        }
        QString err;
        QVERIFY(echem::writeDta(dir_.filePath("none.DTA"), s, pts, "x", 0, {}, "i", &err));
        s.sensors = {echem::TempSensor{"k", "chamber", true, 0}};
        for (auto &p : pts) p.temps << 54.249;
        QVERIFY(echem::writeDta(dir_.filePath("cell.DTA"), s, pts, "x", 0, {}, "i", &err));
        {
            MainWindow w;
            w.show();
            w.openAny({dir_.filePath("none.DTA")});
            QTest::qWait(50);
            QVERIFY(!offered(w));
        }
        {
            MainWindow w;
            w.show();
            w.openAny({dir_.filePath("cell.DTA")});
            QTest::qWait(50);
            QVERIFY(offered(w));
            QString r;   // the table of results and the findings
            for (auto *b : w.findChildren<QTextBrowser *>()) r += b->toPlainText() + '\n';
            for (auto *b : w.findChildren<QTableWidget *>())
                for (auto *i : b->findItems("°C", Qt::MatchContains)) r += i->text() + '\n';
            QVERIFY2(r.contains("54.3 °C (54.3 to 54.3)"), qPrintable(r));   // the same digits in table and sentence
            QVERIFY2(r.contains("Set 60 °C, measured 54.3 °C at the cell.") && !r.contains("The measured value is used."), qPrintable(r));
        }
        {   // none plugged in: said after some seconds; the version stands in the title
            MainWindow w;
            w.show();
            QTRY_VERIFY_WITH_TIMEOUT(!w.findChild<QLabel *>("thermometer")->text().isEmpty(), 15000);
            QVERIFY(w.windowTitle().startsWith("LibreEchem"));
        }
        for (bool used : {true, false}) {
            QSettings set;
            set.beginWriteArray("thermometers", 1);
            set.setArrayIndex(0);
            set.setValue("sensor", "7402@simulated");
            set.setValue("place", "cell");
            set.setValue("used", used);
            set.endArray();
            MainWindow w;
            w.show();
            w.connectSimulator();
            if (used) QTRY_VERIFY(!w.findChild<QLabel *>("thermometer")->isHidden());   // found by its worker: the final state only
            else QVERIFY(w.findChild<QLabel *>("thermometer")->isHidden());
            w.startRun();
            QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 30000);
            QCOMPARE(!button(w, "liveTemperature")->isHidden(), used);
            if (used) button(w, "liveTemperature")->click();
            auto *setup = w.findChild<SetupView *>();
            for (int k = 0; k < methodEntries().size(); ++k)
                if (methodEntries()[k].title == QLatin1String("Conductivity")) setup->selectMethod(k);
            const echem::Sequence seq = setup->sequence();
            QListWidget *steps = nullptr;
            for (auto *l : setup->findChildren<QListWidget *>())
                if (l->count() == seq.steps.size()) steps = l;
            QVERIFY(steps);
            for (int k = 0; k < seq.steps.size(); ++k)
                if (seq.steps[k].step.kind == echem::Technique::Eis) steps->setCurrentRow(k);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            auto *now = setup->findChild<QLabel *>("temperatureNow");
            QVERIFY(now);
            if (used) QTRY_VERIFY_WITH_TIMEOUT(now->text().startsWith("now 23.") && now->text().endsWith(" °C, at the cell"), 5000);
            else QVERIFY(now->text().isEmpty());
            for (const auto &q : setup->sequence().steps) QVERIFY(std::isnan(q.step.tempC));   // never filled in
        }
        QSettings().remove("thermometers");
    }
    // a temperature typed over the measured one is "entered", however close
    void typedTemperature() {
        echem::Step s;
        s.kind = echem::Technique::Eis;
        s.sensors = {echem::TempSensor{"k", "chamber", true, 0}};
        QVector<echem::Point> pts;
        for (int k = 0; k < 41; ++k) {
            echem::Point p;
            p.t = 10 * k, p.f = std::pow(10, 5 - k / 10.0), p.temps = {54.249};
            p.z = 20.0 + 1.0 / (1.0 / 100 + std::complex<double>(0, 2 * M_PI * p.f * 1e-5));
            pts << p;
        }
        QString err;
        const QString path = dir_.filePath("typed.DTA");
        QVERIFY(echem::writeDta(path, s, pts, "x", 0, {}, "i", &err));
        QWidget parent;
        Page *page = nullptr;
        for (Page *p : makeExtraPages(&parent))
            if (p->takes() == QStringList{"eis"} && !p->usesTemperatureOf(path)) {
                p->openFiles({path});
                if (p->usesTemperatureOf(path)) page = p;
            }
        QVERIFY(page);
        const auto rows = [&] {
            QString r;
            for (const View &v : page->views())
                for (const QStringList &l : v.tableRows) r += l.join('|') + '\n';
            return r;
        };
        QVERIFY2(rows().contains("|54.3|measured at the cell|"), qPrintable(rows()));
        QTableWidgetItem *cell = nullptr;
        for (auto *t : page->findChildren<QTableWidget *>())
            if (t->rowCount() == 1 && t->item(0, 1)) cell = t->item(0, 1);
        QVERIFY(cell);
        cell->setText("54.5");
        QVERIFY(!page->usesTemperatureOf(path));
        QVERIFY2(rows().contains("|54.5|entered|"), qPrintable(rows()));
    }
    void theSimulatorMeasures() {
        {   // at 1× a run lasts long enough for the refusal to be checked while it measures
            qputenv("LIBREECHEM_SIM_SPEED", "1");
            MainWindow slow;
            qputenv("LIBREECHEM_SIM_SPEED", "100000");
            slow.show();
            slow.connectSimulator();
            slow.startRun();
            QVERIFY(!menu(slow)->isEnabled());   // locked while it measures
            QVERIFY(!slow.setSimulator(false).isEmpty());   // refused
            QVERIFY(slow.simulator());
            menu(slow)->choose("gamry-1010e");   // by the menu too (as from outside)
            QVERIFY(slow.simulator());
            slow.stopAndWait();
        }
        MainWindow w;
        w.show();
        QVERIFY(w.setSimulator(true).isEmpty());
        QCOMPARE(menu(w)->currentText(), QString("Simulator"));   // chosen in the instrument menu
        QVERIFY(w.findChild<QLabel *>("simBanner")->isVisible());
        QCOMPARE(button(w, "connectBtn")->text(), QString("Connect"));   // the same steps as with the instrument
        button(w, "connectBtn")->click();
        QCOMPARE(button(w, "connectBtn")->text(), QString("Disconnect"));
        QVERIFY(menu(w)->isEnabled());
        w.startRun();
        QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 30000);   // finished
        QVERIFY(!QDir(dir_.filePath("cells")).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
        QVERIFY(w.setSimulator(false).isEmpty());
        QVERIFY(menu(w)->currentText().contains("1010E"));
        QVERIFY(!w.findChild<QLabel *>("simBanner")->isVisible());   // nothing left from the simulator
        QCOMPARE(button(w, "connectBtn")->text(), QString("Connect"));
        w.startRun();                     // no instrument: nothing starts
        QVERIFY(menu(w)->isEnabled());
    }
    // an open calibration keeps its instrument: the menu refuses as setSimulator does
    void calibrationKeepsTheInstrument() {
        MainWindow w;
        w.show();
        w.showCalibration("open");   // on the simulator, not modal
        QVERIFY(w.simulator());
        menu(w)->choose("gamry-1010e");
        QVERIFY(w.simulator());
        QVERIFY(!w.setSimulator(false).isEmpty());
        QCOMPARE(button(w, "connectBtn")->text(), QString("Disconnect"));
        button(w, "connectBtn")->click();   // the dialog's instrument is not pulled from under it
        QCOMPARE(button(w, "connectBtn")->text(), QString("Disconnect"));
        const auto simConnects = [] {
            int n = 0;
            for (const auto &t : echem::trafficSince(0)) n += t.text.contains("simulator connected");
            return n;
        };
        const int before = simConnects();
        w.connectSimulator();   // no new simulator either
        QCOMPARE(simConnects(), before);
        // from outside: connect (also "sim", which matches the Simulator entry) and disconnect are refused
        qputenv("LIBREECHEM_REMOTE", QByteArray("libreechem-test-cal-") + QByteArray::number(QCoreApplication::applicationPid()));
        QString err;
        QVERIFY2(w.remote()->listen(&err), qPrintable(err));
        QLocalSocket s;
        s.connectToServer(w.remote()->socketName());
        const auto ask = [&](const QJsonObject &o) {
            s.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
            for (int k = 0; k < 200 && !s.canReadLine(); ++k) QTest::qWait(10);
            const QJsonObject a = QJsonDocument::fromJson(s.readLine()).object();
            QTest::qWait(50);
            return a;
        };
        for (const char *i : {"sim", "Simulator", "Gamry 1010E"}) {
            const QJsonObject a = ask({{"cmd", "connect"}, {"instrument", i}});
            QVERIFY2(!a["ok"].toBool() && a["error"].toString().contains("calibration"), i);
            QVERIFY(w.simulator());
            QCOMPARE(button(w, "connectBtn")->text(), QString("Disconnect"));
        }
        const QJsonObject d = ask({{"cmd", "do"}, {"name", "disconnect"}});
        QVERIFY2(!d["ok"].toBool() && d["error"].toString().contains("calibration"), qPrintable(QJsonDocument(d).toJson()));
        QCOMPARE(button(w, "connectBtn")->text(), QString("Disconnect"));
        s.disconnectFromServer();
        for (QWidget *d : QApplication::topLevelWidgets())
            if (auto *c = qobject_cast<CalibrationDialog *>(d)) c->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(w.setSimulator(false).isEmpty());
    }
    // chosen by hand in the menu, never kept: the next start is on the instrument
    void theSimulatorIsNotKept() {
        QSettings().setValue("gui/instrument_menu", "gamry-1010e");   // its own start, whatever earlier tests left
        {
            MainWindow w;
            w.show();
            menu(w)->choose("simulator");
            QVERIFY(w.simulator());
            QCOMPARE(QSettings().value("gui/instrument_menu").toString(), QString("gamry-1010e"));
        }
        MainWindow next;
        next.show();
        QVERIFY(!next.simulator());
        QVERIFY(menu(next)->currentText().contains("1010E"));
    }

    // everything in the window has a command: no box, button, list or table that `list` leaves out
    void drivenFromOutside() {
        qputenv("LIBREECHEM_REMOTE", QByteArray("libreechem-test-") + QByteArray::number(QCoreApplication::applicationPid()));
        MainWindow w;
        w.show();
        w.connectSimulator();
        QString err;
        QVERIFY2(w.remote()->listen(&err), qPrintable(err));
        QLocalSocket s;
        s.connectToServer(w.remote()->socketName());
        const auto ask = [&](const QJsonObject &o) {
            s.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
            for (int k = 0; k < 200 && !s.canReadLine(); ++k) QTest::qWait(10);
            const QJsonObject a = QJsonDocument::fromJson(s.readLine()).object();
            QTest::qWait(20);
            return a;
        };
        const auto control = [&](const QString &key, const QString &value) {
            for (const QJsonValue &c : ask({{"cmd", "list"}})["controls"].toArray())
                if (c[key].toString() == value) return c.toObject();
            return QJsonObject();
        };
        {   // a cell of a table: as if typed; not one that only shows something
            QTableWidget t(1, 3, &w);
            t.setObjectName("testTable");
            t.setItem(0, 0, new QTableWidgetItem("file"));
            t.item(0, 0)->setFlags(t.item(0, 0)->flags() & ~Qt::ItemIsEditable);
            t.setItem(0, 1, new QTableWidgetItem("900"));
            t.setItem(0, 2, new QTableWidgetItem("fixed"));
            t.item(0, 2)->setFlags(t.item(0, 2)->flags() | Qt::ItemIsUserCheckable);
            t.item(0, 2)->setCheckState(Qt::Unchecked);
            t.show();
            int edits = 0;
            connect(&t, &QTableWidget::itemChanged, this, [&](QTableWidgetItem *) { ++edits; });
            const auto put = [&](int row, int column, const QJsonValue &v) {
                return ask({{"cmd", "set"}, {"name", "testTable"}, {"row", row}, {"column", column}, {"value", v}})["ok"].toBool();
            };
            QVERIFY(put(1, 2, 1600));
            QCOMPARE(t.item(0, 1)->text(), QString("1600"));
            QVERIFY(put(1, 2, "2500"));
            QCOMPARE(t.item(0, 1)->text(), QString("2500"));
            QVERIFY(put(1, 3, true));
            QCOMPARE(t.item(0, 2)->checkState(), Qt::Checked);
            QCOMPARE(edits, 3);
            QVERIFY(!put(1, 1, "other") && !put(1, 1, true) && !put(1, 2, true) && !put(2, 2, 1) && !put(1, 4, 1));
            QCOMPARE(t.item(0, 0)->text(), QString("file"));
            QCOMPARE(edits, 3);
        }
        w.selectSetup(0);
        const qsizetype steps = control("name", "stepList")["items"].toArray().size();
        QVERIFY(steps > 1);
        QVERIFY(!control("name", "stepList")["items"].toArray()[0].toString().isEmpty());
        QVERIFY(!ask({{"cmd", "click"}, {"text", "Add step"}})["ok"].toBool());   // which?
        const QString item = control("text", "Add step")["items"].toArray()[0].toObject()["text"].toString();
        QVERIFY(ask({{"cmd", "click"}, {"text", "Add step"}, {"item", item.isEmpty() ? "GITT pulses" : item}})["ok"].toBool());
        QCOMPARE(control("name", "stepList")["items"].toArray().size(), steps + 1);
        QVERIFY(ask({{"cmd", "set"}, {"name", "stepList"}, {"value", 1}})["ok"].toBool());
        QCOMPARE(w.findChild<QListWidget *>("stepList")->currentRow(), 0);
        bool said = false;
        for (const QJsonValue &t : ask({{"cmd", "texts"}})["texts"].toArray()) said |= t.toString().contains("· sequence");
        QVERIFY(said);
        // every page of analysis and both other views
        QStringList without;
        for (int m = 0; m < 24; ++m) {
            w.selectSetup(m);
            for (int v = 0; v < 3; ++v) {
                w.showView(v);
                QTest::qWait(5);
                QSet<QString> kinds;
                for (const QJsonValue &c : ask({{"cmd", "list"}})["controls"].toArray()) kinds << c["type"].toString();
                for (auto *c : w.findChildren<QWidget *>()) {
                    if (!c->isVisible() || c->focusPolicy() == Qt::NoFocus || c->objectName().startsWith("qt_")) continue;
                    const bool known = qobject_cast<QAbstractButton *>(c) || qobject_cast<QComboBox *>(c) || qobject_cast<QAbstractSpinBox *>(c) || qobject_cast<QLineEdit *>(c) ||
                                       qobject_cast<QTabBar *>(c) || qobject_cast<QListWidget *>(c) || qobject_cast<QPlainTextEdit *>(c) || qobject_cast<QTextEdit *>(c) ||
                                       qobject_cast<QTableWidget *>(c) || qobject_cast<QTabWidget *>(c) || qobject_cast<QScrollArea *>(c) || qobject_cast<QMenuBar *>(c);
                    if (!known && !qobject_cast<QLabel *>(c)) without << QString::fromLatin1(c->metaObject()->className()) + ' ' + c->objectName();
                    if (qobject_cast<QTableWidget *>(c)) QVERIFY(kinds.contains("table"));
                }
            }
        }
        without.removeDuplicates();
        without.removeAll("Plot ");   // drawn: "zoom"
        qInfo() << "no command:" << without;
        QVERIFY2(without.isEmpty(), qPrintable(without.join(", ")));
        qunsetenv("LIBREECHEM_REMOTE");
    }

    // Settings > Appearance in the running window: every colour as in a window that began in that theme
    void themeInTheRunningWindow() {
        const auto open = [](MainWindow &w) {
            w.show();
            w.connectSimulator();
            w.selectSetup(0);
            w.startRun();
            QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 30000);
            QTest::qWait(300);
            for (int v : {0, 1, 2}) w.showView(v), QTest::qWait(20);
        };
        Theme::apply(qApp, "light");
        QStringList light, dark;
        { MainWindow w; open(w); light = coloursOf(w); }
        Theme::apply(qApp, "dark");
        MainWindow w;
        open(w);
        dark = coloursOf(w);
        QVERIFY(dark.size() > 40 && dark.filter("methodList").size() > 3 && light != dark);
        Theme::apply(qApp, "light");
        QCoreApplication::processEvents();
        QCOMPARE(differ(coloursOf(w), light), QString());
        Theme::apply(qApp, "dark");
        QCoreApplication::processEvents();
        QCOMPARE(differ(coloursOf(w), dark), QString());
    }

    void durations() {
        SiSpinBox b;
        b.setRange(0, 60000);
        b.setDecimals(1);
        b.setSuffix(" min");
        b.setValue(480);
        QCOMPARE(b.text(), QString("8 h 0 min"));
        const QVector<QPair<QString, double>> typed{{"480", 480}, {"8 h", 480}, {"8 h 0 min", 480}, {"8h30min", 510}, {"1,5 h", 90}, {"90 s", 1.5}, {"30", 30}, {"0", 0}};
        for (const auto &[text, min] : typed) {
            QVERIFY2(b.typeText(text), qPrintable(text));
            QCOMPARE(b.value(), min);
        }
        QVERIFY(b.typeText("20 s"));
        QCOMPARE(b.text(), QString("20 s"));
        QVERIFY(!b.typeText("8 x") && !b.typeText("5 m"));
        QCOMPARE(b.text(), QString("20 s"));
        b.setSuffix(" s");
        b.setValue(3600);
        QCOMPARE(b.text(), QString("1 h 0 min"));
        b.setValue(0.5);
        QCOMPARE(b.text(), QString("500 ms"));
    }
    // LIBREECHEM_LABELS=file: every setting of every method with its value, to be read through
    void settingsOfEveryMethod() {
        MainWindow w;
        w.show();
        w.connectSimulator();
        w.showView(0);
        QListWidget *steps = nullptr;   // Set up's (Measure has a list of steps, too)
        for (auto *l : w.findChildren<QListWidget *>())
            if (l->count() && l->itemWidget(l->item(0)) && l->isVisible()) steps = l;
        QVERIFY(steps);
        QStringList out;
        const int n = int(methodEntries().size());
        for (int m = 0; m < n; ++m) {
            w.selectSetup(m);
            for (int k = 0; k < steps->count(); ++k) {
                steps->setCurrentRow(k);
                QCoreApplication::processEvents();
                for (auto *f : w.findChildren<QFormLayout *>())
                    for (int r = 0; r < f->rowCount(); ++r) {
                        auto *li = f->itemAt(r, QFormLayout::LabelRole), *fi = f->itemAt(r, QFormLayout::FieldRole);
                        auto *l = li ? qobject_cast<QLabel *>(li->widget()) : nullptr;
                        QWidget *x = fi ? fi->widget() : nullptr;
                        if (!x) continue;
                        const auto *c = qobject_cast<QComboBox *>(x);
                        out << (l ? l->text() : QString()) + " = " + (c ? c->currentText() : x->property("text").toString());
                        QVERIFY2(l || !c, qPrintable("a box without a name: " + out.last()));
                    }
            }
        }
        const int all = int(out.size());
        out.removeDuplicates();
        QFile f(qEnvironmentVariable("LIBREECHEM_LABELS"));
        if (!f.fileName().isEmpty() && f.open(QIODevice::WriteOnly)) f.write(out.join('\n').toUtf8());
        QVERIFY2(n > 20 && all > 4 * n, qPrintable(QString("%1 settings of %2 methods").arg(all).arg(n)));
    }
    // Set up and Measure at every width the window allows: no text of a label, button, box or step cut
    static QString cutText(QWidget *w) {
        for (auto *c : w->findChildren<QWidget *>()) {
            if (!c->isVisible() || c->visibleRegion().isEmpty() || c->objectName().startsWith("qt_")) continue;
            const auto say = [&](const QString &text, int need, int has) {
                return QStringLiteral("%1 \"%2\" needs %3, has %4").arg(c->metaObject()->className(), text.left(60)).arg(need).arg(has);
            };
            if (const auto *l = qobject_cast<QLabel *>(c)) {
                if (l->text().isEmpty()) continue;
                if (l->wordWrap() && l->height() < l->heightForWidth(l->width())) return say(l->text(), l->heightForWidth(l->width()), l->height());
                if (l->minimumSizeHint().width() > l->width() && l->sizePolicy().horizontalPolicy() != QSizePolicy::Ignored)
                    return say(l->text(), l->minimumSizeHint().width(), l->width());
            } else if (const auto *b = qobject_cast<QAbstractButton *>(c)) {
                if (!b->text().isEmpty() && b->width() < b->sizeHint().width()) return say(b->text(), b->sizeHint().width(), b->width());
            } else if (const auto *e = qobject_cast<QLineEdit *>(c)) {
                if (!e->isReadOnly() && e->fontMetrics().horizontalAdvance(e->text()) + 4 > e->width())
                    return say(e->text(), e->fontMetrics().horizontalAdvance(e->text()) + 4, e->width());
            } else if (const auto *b = qobject_cast<QComboBox *>(c)) {
                if (b->fontMetrics().horizontalAdvance(b->currentText()) + 24 > b->width())
                    return say(b->currentText(), b->fontMetrics().horizontalAdvance(b->currentText()) + 24, b->width());
            }
            if (const auto *v = qobject_cast<QListWidget *>(c); v && v->sizeHintForColumn(0) > v->viewport()->width()) {
                bool cards = false;   // the steps are widgets that wrap: their labels are read above
                for (int k = 0; k < v->count(); ++k) cards |= v->itemWidget(v->item(k)) != nullptr;
                if (!cards) return say(v->objectName(), v->sizeHintForColumn(0), v->viewport()->width());
            }
            // a part of the window outside what holds it (a scrolled area apart)
            const auto *in = c->parentWidget();
            if (in->objectName() != "qt_scrollarea_viewport" && qobject_cast<QAbstractButton *>(c) && !in->rect().contains(c->geometry()))
                return say(c->property("text").toString(), c->geometry().right(), in->width());
        }
        return {};
    }
    void everyWidth_data() {
        QTest::addColumn<int>("tab");
        QTest::addColumn<int>("method");
        for (int m : {0, 2, 5, 9, 14}) QTest::addRow("Set up, method %d", m) << 0 << m;
        QTest::newRow("Measure") << 1 << 0;
    }
    void everyWidth() {
        QFETCH(int, tab);
        QFETCH(int, method);
        Theme::apply(qApp, method % 2 ? "light" : "dark");
        MainWindow w;
        w.show();
        w.connectSimulator();
        w.selectSetup(method);
        if (tab == 1) {
            w.startRun();
            QTRY_VERIFY_WITH_TIMEOUT(menu(w)->isEnabled(), 30000);
            QTest::qWait(300);   // the last drawing: what it says when finished stays
            QCOMPARE(w.findChild<QProgressBar *>()->value(), w.findChild<QProgressBar *>()->maximum());
        } else {
            w.showView(0);
        }
        const int least = w.minimumSizeHint().width();
        QVERIFY2(least <= 919, qPrintable(QString::number(least)));
        const QString shots = qEnvironmentVariable("LIBREECHEM_SHOTS");
        QStringList cut;
        for (int width = least; width <= 2000; width += width < 1200 ? 7 : 31) {
            w.resize(width, 768);
            for (int k = 0; k < 4; ++k) QCoreApplication::processEvents();
            QCOMPARE(w.width(), width);
            const QString c = cutText(&w);
            if (!c.isEmpty()) cut << QStringLiteral("%1 px: ").arg(width) + c;
        }
        for (const QString &theme : {QStringLiteral("dark"), QStringLiteral("light")})
            for (const QSize &size : {QSize(919, 768), QSize(1366, 768), QSize(1536, 864)}) {
                if (shots.isEmpty() || (method && method != 5)) continue;
                Theme::apply(qApp, theme);
                w.resize(size);
                QTest::qWait(150);
                QVERIFY(w.grab().save(QStringLiteral("%1/%2-%3-%4-%5.png").arg(shots).arg(tab).arg(method).arg(theme).arg(size.width())));
            }
        if (!cut.isEmpty()) QFAIL(qPrintable(QStringLiteral("%1 widths, ").arg(cut.size()) + cut.first() + " ... " + cut.last()));
    }
};

QTEST_MAIN(EchemWindowTest)
#include "test_echemwindow.moc"
