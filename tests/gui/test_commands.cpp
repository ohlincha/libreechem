// Everything by name from outside (libreechem-cli): names, dialogs, and the rule for a real instrument. No device: the
// run stands in for it (WindowCommands::real says yes). Commands come from a second thread, over the socket; a watchdog
// closes and names a dialog that stays open.
#include "../g1010fake.h"
#include "app/acqviews.h"
#include "app/mainwindow.h"
#include "core/xytext.h"
#include "app/remote.h"
#include "app/remotename.h"
#include "app/samples.h"
#include "app/windowcommands.h"

#include <QApplication>
#include <QDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLocalSocket>
#include <QMenuBar>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QRegularExpression>
#include <QLabel>
#include <cmath>
#include <QThread>
#include <QTimer>

class CommandsTest : public QObject {
    Q_OBJECT
    SettingsInMemory settings_;
    QTemporaryDir dir_;
    MainWindow *w_ = nullptr;
    QString socket_;

    static QJsonObject send(const QString &socket, const QJsonObject &o) {
        QLocalSocket s;
        s.connectToServer(socket);
        if (!s.waitForConnected(5000)) return {{"error", "no window"}, {"code", 2}};
        s.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n');
        QByteArray in;
        while (!in.contains('\n') && s.waitForReadyRead(20000)) in += s.readAll();
        return QJsonDocument::fromJson(in).object();
    }
    QStringList failed_;
    void check(bool ok, const QString &what) { if (!ok) failed_ << what; }
    QJsonObject ask(const QJsonObject &o) { return send(socket_, o); }
    template <class F> auto gui(F f) {   // from the second thread: something about the window itself
        decltype(f()) r{};
        QMetaObject::invokeMethod(w_, [&] { r = f(); }, Qt::BlockingQueuedConnection);
        return r;
    }
    bool until(const std::function<bool()> &f) {
        for (int k = 0; k < 200; ++k, QThread::msleep(50))
            if (gui(f)) return true;
        return false;
    }
    // the commands run in a second thread; this one only serves the window (a dialog's own loop included)
    void outside(const std::function<void()> &script) {
        failed_.clear();
        QScopedPointer<QThread> t(QThread::create(script));
        QEventLoop loop;
        connect(t.data(), &QThread::finished, &loop, &QEventLoop::quit);
        QTimer dog;
        dog.setSingleShot(true);
        connect(&dog, &QTimer::timeout, this, [this] {
            if (auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                failed_ << "still open: " + d->windowTitle();
                d->done(0);
            }
        });
        dog.start(40000);
        t->start();
        loop.exec();
        t->wait();
        QVERIFY2(failed_.isEmpty(), qPrintable(failed_.join("; ")));
    }
    QJsonObject run(const QString &name, const QStringList &args = {}) {
        return ask({{"cmd", "do"}, {"name", name}, {"args", QJsonArray::fromStringList(args)}, {"cwd", dir_.path()}});
    }
    bool good(const QString &name, const QStringList &args = {}) {
        const QJsonObject o = run(name, args);
        if (!o.value("ok").toBool()) qWarning("%s: %s", qPrintable(name), QJsonDocument(o).toJson(QJsonDocument::Compact).constData());
        return o.value("ok").toBool();
    }
    void chooseHold() {   // Set up: a single hold; its place in the list is looked for once
        static int at = -1;
        if (at >= 0) w_->selectSetup(at);
        for (int k = 0; k < 80 && QSettings().value("setup/methodKey") != "single/hold"; ++k) w_->selectSetup(at = k);
        QCOMPARE(QSettings().value("setup/methodKey").toString(), "single/hold");
    }

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName("libreechem-test-commands");
        QSettings().clear();
        qputenv("LIBRE_SIMULATED_THERMOMETER", "1");   // no device is opened
        qputenv("LIBREECHEM_DATA", dir_.path().toUtf8());
        socket_ = QStringLiteral("libreechem-commands-%1").arg(QCoreApplication::applicationPid());
        qputenv("LIBREECHEM_REMOTE", socket_.toUtf8());
        socket_ = remoteSocketName(QStringLiteral("LibreEchem"), nullptr, true);   // the full name, as the window has it
        QVERIFY(!socket_.isEmpty());
    }
    void init() {
        w_ = new MainWindow;
        w_->show();
        w_->setSimulator(true);   // never looks for a device
        QVERIFY(w_->remote()->listen());
    }
    void cleanup() {
        while (auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {   // left by a failure
            d->done(0);
            QTest::qWait(50);
            if (QApplication::activeModalWidget() == d) return;   // (a calibration at work: the window stays)
        }
        delete w_;
    }

    void everyControlHasAName() {
        const QStringList bad = w_->remote()->commands()->unclear();
        QVERIFY2(bad.isEmpty(), qPrintable(QStringLiteral("%1 unclear: ").arg(bad.size()) + bad.mid(0, 12).join(", ")));
    }
    void everyMenuDialog() {
        outside([this] {
            for (const QString &m : {"file.open", "file.save-report", "file.samples", "instrument.usb-thermometer",
                                     "instrument.calibrate-current-ranges", "help.about-libreechem"}) {
                const QJsonObject o = run(m);
                check(o.value("ok").toBool(), m);
                if (o.contains("dialog")) {
                    const QStringList bad = gui([this] { return w_->remote()->commands()->unclear(); });
                    check(bad.isEmpty(), m + ": " + bad.mid(0, 9).join(", "));
                    check(!run("start").value("ok").toBool(), m + ": the dialog first");
                }
                for (const QString &a : {"cancel", "close", "ok"})
                    if (run("state").contains("dialog")) run("answer", {a});
                check(until([] { return !QApplication::activeModalWidget(); }), m + " stays open");
            }
        });
    }
    void generalCommands() {
        outside([this] {
            for (const char *c : {"state", "texts"}) check(good(c), c);
            check(good("picture", {"a.png"}) && QFile::exists(dir_.filePath("a.png")), "picture");
            for (const QJsonValue &p : run("page").value("pages").toArray()) check(good("page", {p.toString()}), p.toString());
            check(run("no.such").value("code").toInt() == 2, "unknown command");
            check(run("open", {"missing.dta"}).value("code").toInt() == 1, "missing file");
            check(!run("settings.remote-control", {"off"}).value("ok").toBool(), "no switch for remote control");
            check(ask({{"cmd", "status"}}).value("ok").toBool(), "status");   // the older commands
            check(!ask({{"cmd", "connect"}, {"instrument", "practice"}}).value("ok").toBool(), "no practice alias");
            check(!ask({{"cmd", "connect"}, {"instrument", "practice 1010E"}}).value("ok").toBool(), "practice never picks the real instrument");
            check(ask({{"cmd", "connect"}, {"instrument", "Simulator"}}).value("ok").toBool(), "older connect");
            check(until([this] { return w_->findChild<QPushButton *>("connectBtn")->text() == "Disconnect"; }), "connected");
        });
    }
    void measuresAndStops() {
        outside([this] {
            check(good("connect"), "connect");
            check(good("start"), "start");
            check(!run("simulator", {"off"}).value("ok").toBool(), "simulator off while measuring");
            check(run("state").value("simulator").toBool(), "state: simulator");
            check(good("stop"), "stop");
            check(until([this] { return w_->findChild<QWidget *>("instrumentMenu")->isEnabled(); }), "stopped");
            check(good("disconnect"), "disconnect");
        });
    }
    // a pair of fields in one step: each has a name of its own, not its place
    void fieldsSayWhatTheyAre() {
        outside([this] {
            QStringList names;
            for (const QJsonValue &c : run("commands").value("commands").toArray()) names << c.toObject().value("name").toString();
            check(names.size() > 100, "commands listed");
            for (const QString &n : names) check(!n.contains(QRegularExpression("-(first|second|third|[0-9])$")), n);
            for (const char *n : {"cv.electrons", "cv.concentration", "macmullin.layer-thickness-uncertainty", "corrosion.stern-geary-b"})
                check(names.contains(n), n);
        });
    }
    // results kept by 0.8.0 carry the names of that version: found again beside new ones
    void olderResultNames() {
        QCOMPARE(SampleStore::currentName("Deviation", "%"), QString("Deviation from the resistor's nominal value"));
        QCOMPARE(SampleStore::currentName("Drift at the end", "mV/min"), QString("Potential drift at the end"));
        QCOMPARE(SampleStore::currentName("Drift at the end", "%/min"), QString("Current drift at the end of the hold"));
        QCOMPARE(SampleStore::currentName("Peak potential", "V"), QString("Peak potential"));
    }
    void circuitBuilder() {
        outside([this] {
            check(good("page", {"impedance"}), "page");
            const QJsonObject o = run("impedance.build");
            check(o.contains("dialog"), "open: " + QJsonDocument(o).toJson(QJsonDocument::Compact));
            const QStringList bad = gui([this] { return w_->remote()->commands()->unclear(); });
            check(bad.isEmpty(), bad.join(", "));
            check(good("build-a-circuit.add-in-series"), "add");
            check(good("build-a-circuit.undo"), "undo");
            check(good("build-a-circuit.add-in-parallel"), "add");
            check(good("answer", {"use this circuit"}), "use");
            check(until([] { return !QApplication::activeModalWidget(); }), "closed");
        });
    }
    void exportQuestion() {
        QFile f(dir_.filePath("sweep 10mV.txt"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("XY\r\n\tCURVE1 (made.dta)\r\n");
        for (int k = 0; k <= 400; ++k) {
            const double e = k <= 200 ? 0.002 * k : 0.002 * (400 - k), sign = k <= 200 ? 1 : -1;
            f.write(QStringLiteral("%1\t%2\r\n").arg(e, 0, 'e', 3).arg(sign * (1e-5 + 1e-4 * std::exp(-std::pow((e - 0.2) / 0.03, 2))), 0, 'e', 3).toLatin1());
        }
        f.close();
        outside([&] {
            const QJsonObject o = run("open", {f.fileName()});
            check(o.contains("dialog") || run("state").contains("dialog"), "open: " + QJsonDocument(o).toJson(QJsonDocument::Compact));
            const QStringList bad = gui([this] { return w_->remote()->commands()->unclear(); });
            check(bad.isEmpty(), bad.join(", "));
            check(good("text-export.scan-rate", {"20"}), "scan rate");
            check(good("answer", {"ok"}), "ok");
            check(until([] { return !QApplication::activeModalWidget(); }), "closed");
        });
        QCOMPARE(echem::xyAnswer(f.fileName()).scanRate, 0.02);
    }
    // the mark on disk: there while the cell is on, gone when it is confirmed off; left behind, the window says so
    void lastSessionLeftTheCellOn() {
        auto *note = w_->findChild<QLabel *>("cellNote");
        EisFake *fake = standIn();
        chooseHold();
        QVariantMap left;
        outside([&] {
            check(good("start"), "start");
            check(until([&] { return fake->cell == CellOn; }), "cell on");
            gui([&] {   // what a crash now would leave on disk
                QSettings s;
                for (const QString &k : s.allKeys())
                    if (k.startsWith("g1010/")) left[k] = s.value(k);
                return 0;
            });
            check(!left.isEmpty(), "marked");
            check(!echem::G1010Instrument::cellLeftOn(), "a second window during the run");
            check(good("stop"), "stop");
        });
        QTRY_VERIFY(w_->findChild<QWidget *>("instrumentMenu")->isEnabled());
        QVERIFY(!echem::G1010Instrument::cellLeftOn());
        QVERIFY(!left.isEmpty());
        for (auto i = left.cbegin(); i != left.cend(); ++i) QSettings().setValue(i.key(), i.value());
        w_->setSimulator(true);
        w_->useInstrument(nullptr);
        QVERIFY(!note->isVisible());   // the simulator has no cell
        w_->setSimulator(false);
        QVERIFY(note->isVisible());
        QCOMPARE(note->text(), QString("The last session ended without switching the cell off. Connect switches it off."));
        auto *again = new EisFake;
        again->filters = false;
        again->cell = CellOn;
        auto g = std::make_shared<echem::G1010Instrument>();
        QString e;
        QVERIFY2(g->connectOver(std::unique_ptr<echem::G1010Link::Transport>(again), &e), qPrintable(e));
        QCOMPARE(int(again->cell), int(CellOff));
        w_->useInstrument(g);
        QVERIFY(!note->isVisible());
        w_->useInstrument(nullptr);
        QVERIFY(!note->isVisible());   // confirmed: gone for good
    }
    // the 1010E's stand-in in the window: the bytes of "cell off" are its last cell order after every kind of stop
    EisFake *standIn(double ohms = 2000) {
        auto *fake = new EisFake;
        fake->filters = false;
        fake->ohms = ohms;
        QSettings().remove("g1010");
        auto g = std::make_shared<echem::G1010Instrument>();
        g->setFrequencyPause(200);
        QString e;
        if (!g->connectOver(std::unique_ptr<echem::G1010Link::Transport>(fake), &e)) qWarning("%s", qPrintable(e));
        w_->useInstrument(g);
        return fake;
    }
    void stopSwitchesTheCellOff_data() {
        QTest::addColumn<QString>("how");
        for (const char *h : {"stop", "dialog", "gone", "quit"}) QTest::newRow(h) << h;
    }
    void stopSwitchesTheCellOff() {
        QFETCH(QString, how);
#ifdef Q_OS_MACOS
        if (how == "dialog") QSKIP("the About box of macOS does not wait for an answer");
#endif
        EisFake *fake = standIn();
        chooseHold();
        outside([&] {
            check(good("start"), "start");
            check(until([&] { return fake->cell == CellOn; }), "cell on");
            QThread::msleep(300);
            check(fake->cell == CellOn, "still on: every client has gone since, the run goes on");
            if (how == "gone") {   // a client that leaves without waiting for its answer
                QLocalSocket s;
                s.connectToServer(socket_);
                s.waitForConnected(5000);
                s.write("{\"cmd\":\"do\",\"name\":\"stop\"}\n");
                s.waitForBytesWritten(2000);
                s.abort();
                check(until([&] { return fake->cell == CellOff; }), "off");
                return;
            }
            if (how == "dialog") check(run("help.about-libreechem").contains("dialog"), "a dialog open");
            if (how == "quit") {
                gui([this] { w_->stopAndWait(); return 0; });
                check(fake->cell == CellOff, "off before the program ends");
                return;
            }
            const QJsonObject o = run("stop");
            check(o.value("cell").toString() == "off", "answer: " + QJsonDocument(o).toJson());
            check(fake->cell == CellOff, "off when answered");
            if (how == "dialog") check(good("answer", {"ok"}), "closed");
        });
        QTRY_VERIFY(w_->findChild<QWidget *>("instrumentMenu")->isEnabled());
    }
    // a stop while the run is only starting (every answer of the instrument late), from outside and by the window's button
    void stopWhileStarting_data() {
        QTest::addColumn<bool>("button");
        QTest::addColumn<int>("after");   // ms after the start; -1: start and stop in one go
        for (bool button : {false, true})
            for (int after : {-1, 0, 400, 1500, 2600, 3200}) QTest::addRow("%s, %d ms", button ? "button" : "command", after) << button << after;
    }
    void stopWhileStarting() {
        QFETCH(bool, button);
        QFETCH(int, after);
        EisFake *fake = standIn();
        chooseHold();
        fake->answerMs = 60;
        outside([&] {
            if (after < 0 && !button) {   // two clients at the same moment: the stop is read before the start's click happened
                QLocalSocket a, b;
                a.connectToServer(socket_), b.connectToServer(socket_);
                a.waitForConnected(5000), b.waitForConnected(5000);
                a.write("{\"cmd\":\"do\",\"name\":\"start\"}\n"), b.write("{\"cmd\":\"do\",\"name\":\"stop\"}\n");
                a.waitForBytesWritten(2000), b.waitForBytesWritten(2000);
                QThread::msleep(200);
                check(until([&] { return w_->findChild<QWidget *>("instrumentMenu")->isEnabled(); }), "the stop was lost");
                check(fake->cell != CellOn, "cell on");
                if (!failed_.isEmpty()) run("stop");
                return;
            } else {
                check(good("start"), "start");
                if (after > 0) QThread::msleep(ulong(after));
            }
            QElapsedTimer t;
            t.start();
            int ons = 0;
            if (button) {
                ons = gui([&] {
                    for (auto *x : w_->findChildren<QPushButton *>("stop"))
                        if (x->isVisible()) QTest::mouseClick(x, Qt::LeftButton);
                    return fake->cellOns.load();
                });
                check(until([&] { return w_->findChild<QWidget *>("instrumentMenu")->isEnabled(); }), "ended");
            } else {
                check(run("stop").value("cell").toString() == "off", "answer");
                ons = fake->cellOns;
            }
            check(t.elapsed() < 5000, QStringLiteral("took %1 ms").arg(t.elapsed()));
            QThread::msleep(300);
            check(fake->cell != CellOn && fake->cellOns == ons, "the cell went on after the stop");
            check(!gui([this] { return !w_->findChild<QWidget *>("instrumentMenu")->isEnabled(); }), "still running");
        });
    }
    // a slow computer: the instrument sends points faster than the window shows them. The stop still gets through
    void stopDuringManyPoints() {
        struct Flood : echem::Instrument {
            std::atomic_bool on{false}, through{false};
            QString name() const override { return "made"; }
            bool simulated() const override { return false; }
            bool run(const echem::Step &s, double, const std::function<void(const echem::Point &)> &point, const std::atomic_bool &stop, QString *) override {
                on = true;
                for (int k = 0; k < 8000 && !stop; ++k) {
                    echem::Point p;
                    p.t = k * 1e-3, p.v = 0.1, p.i = 1e-6;
                    point(p);
                    if (s.kind == echem::Technique::Ocp && k > 10) break;
                    QThread::msleep(1);
                }
                on = false;
                through = !stop && s.kind != echem::Technique::Ocp;
                return !stop;
            }
        };
        auto flood = std::make_shared<Flood>();
        w_->useInstrument(flood);
        auto *view = w_->findChild<MeasureView *>();
        QVERIFY(view);
        connect(view, &MeasureView::readingsChanged, view, [] { QThread::msleep(4); });
        chooseHold();
        outside([&] {
            QElapsedTimer t;
            t.start();
            check(good("start"), "start");
            const qint64 started = t.elapsed();
            check(run("stop").contains("cell"), "answer");
            check(!flood->on && !flood->through, "the window took no command until the last point had come");
            check(t.elapsed() - started < 1500, QStringLiteral("start took %1 ms, start and stop %2 ms").arg(started).arg(t.elapsed()));
        });
    }
    void stopSwitchesACalibrationOff() {
        EisFake *fake = standIn();
        outside([&] {
            check(good("instrument.calibrate-current-ranges"), "open");
            check(good("calibrate-current-ranges.calibrate"), "calibrate");
            check(until([&] { return fake->cell > CellOff; }), "cell on");
            check(run("stop").value("cell").toString() == "off", "answer");
            check(fake->cell == CellOff, "off when answered");
            check(good("answer", {"close"}), "close");
        });
    }
    // the rule for a real instrument
    void aPersonsDialogIsFinishedByAPerson() {
        w_->connectSimulator();
        w_->remote()->commands()->real = [] { return true; };
        QTest::mouseClick(w_, Qt::LeftButton, {}, QPoint(2, 2));   // a person at the window
        QTimer::singleShot(0, w_, [this] {
            for (QAction *a : w_->menuBar()->actions())
                if (a->menu())
                    for (QAction *x : a->menu()->actions())
                        if (x->text().startsWith("Calibrate")) x->trigger();
        });
        outside([this] {
            check(until([] { return QApplication::activeModalWidget() != nullptr; }), "open");
            check(!run("answer", {"calibrate"}).value("ok").toBool(), "answer");
            check(!run("calibrate-current-ranges.calibrate").value("ok").toBool(), "by name");
            check(!ask({{"cmd", "click"}, {"text", "Calibrate"}}).value("ok").toBool(), "older click");
            check(good("stop"), "stop");
            check(good("answer", {"close"}), "close");
            check(until([] { return !QApplication::activeModalWidget(); }), "closed");
        });
    }
    // Take over: a click asked for before it does not happen after it; every connected client is cut off
    void takeOverCancelsWhatWaits() {
        auto *probe = new QPushButton(QStringLiteral("Probe"), w_->centralWidget());
        probe->setObjectName(QStringLiteral("takeOverProbe"));
        probe->show();
        int clicks = 0;
        connect(probe, &QPushButton::clicked, this, [&clicks] { ++clicks; });
        const QJsonObject click{{"cmd", "click"}, {"name", "takeOverProbe"}};
        QLocalSocket a, b;
        // one after the other, the event loop running in between (Windows: the server makes the pipe's next instance
        // only then); the window has both: each is answered
        for (QLocalSocket *c : {&a, &b}) {
            c->connectToServer(socket_);
            QTRY_COMPARE_WITH_TIMEOUT(c->state(), QLocalSocket::ConnectedState, 3000);
            c->write("{\"cmd\":\"status\"}\n");
            QTRY_VERIFY(c->canReadLine());
            c->readAll();
        }
        QVERIFY(w_->findChild<QWidget *>("remoteTakeOver")->isVisible());
        QVERIFY(w_->remote()->handle(click).value("ok").toBool());   // the click waits for the event loop
        w_->findChild<QPushButton *>("remoteTakeOver")->click();
        QTest::qWait(200);
        QCOMPARE(clicks, 0);
        QTRY_COMPARE(a.state(), QLocalSocket::UnconnectedState);
        QTRY_COMPARE(b.state(), QLocalSocket::UnconnectedState);
        QVERIFY(w_->remote()->listening());
        QVERIFY(w_->remote()->handle(click).value("ok").toBool());   // the next session's click goes through
        QTRY_COMPARE(clicks, 1);
        delete probe;
    }
    void takeOverWithADialogOpen() {
        w_->connectSimulator();
        w_->remote()->commands()->real = [] { return true; };
        outside([this] {
            check(good("instrument.calibrate-current-ranges"), "open");
            check(good("calibrate-current-ranges.calibrate"), "calibrate");   // goes on after its command
            check(good("stop"), "stop");
            auto take = [] {
                QWidget *d = QApplication::activeModalWidget();
                return d ? d->findChild<QPushButton *>("remoteTakeOverDialog") : nullptr;
            };
            check(until([take] { return take() != nullptr; }), "Take over beside the dialog");
            gui([take] { if (take()) take()->click(); return 0; });
            check(gui([this] { return w_->remote()->listening(); }), "still listening");   // the session ended, not remote control
            check(good("state"), "a new session");   // the dialog is the person's now
            check(!run("calibrate-current-ranges.calibrate").value("ok").toBool(), "the person's dialog");
            check(until([] {
                      auto *b = QApplication::activeModalWidget() ? QApplication::activeModalWidget()->findChild<QPushButton *>("calibrationStop") : nullptr;
                      return b && !b->isEnabled();
                  }), "stopped");
            check(good("answer", {"close"}), "close");
            check(until([] { return !QApplication::activeModalWidget(); }), "closed");
        });
    }
};

QTEST_MAIN(CommandsTest)
#include "test_commands.moc"
