#include "app/thermo.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QSettings>
#include <QTimer>

using namespace echem;

ThermoLabel::ThermoLabel(QWidget *parent) : QLabel(parent) {
    setObjectName(QStringLiteral("thermometer"));
    setStyleSheet(QStringLiteral("color: palette(window-text); font-size: 14px"));   // as the other text, not the status bar's small grey
    simulated_ = qEnvironmentVariableIsSet("LIBRE_SIMULATED_THERMOMETER");
    open();
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] { refresh(); });
    timer->start(1000);
}

void ThermoLabel::open() {
    empty_ = 0;
    t_ = std::make_shared<Thermometer>(simulated_ ? simulatedThermometer() : usbThermometers());
    load();
    t_->start([sink = sink_](qint64 ms, const ThermoReading &r) {
        std::lock_guard<std::mutex> g(sink->mx);
        if (sink->log) sink->log->add(ms, r.celsius, r.info.key, r.atCell, r.name, r.probes, r.humidity);
    });
    refresh();
}

void ThermoLabel::setSimulated(bool on) {
    on = on || qEnvironmentVariableIsSet("LIBRE_SIMULATED_THERMOMETER");   // demonstrations and pictures
    if (on == simulated_) return;
    simulated_ = on;
    open();
}

void ThermoLabel::setLog(std::shared_ptr<TemperatureLog> log) {
    std::lock_guard<std::mutex> g(sink_->mx);
    sink_->log = std::move(log);
}

bool ThermoLabel::logging() const {
    std::lock_guard<std::mutex> g(sink_->mx);
    return sink_->log != nullptr;
}

std::function<QVector<TempSensor>()> ThermoLabel::source() const {
    return [t = t_] {
        QVector<TempSensor> v;
        for (const ThermoReading &r : t->readings())
            if (r.used) v << TempSensor{r.info.key, r.name, r.atCell, r.celsius, r.probes, r.info.internal(), r.humidity};
        return v;
    };
}

QString ThermoLabel::now() const {
    for (const ThermoReading &r : t_->readings())   // those at the cell first
        if (r.used && std::isfinite(r.celsius))
            return QStringLiteral("now %1, %2").arg(temperatureText(r.celsius), r.atCell ? QStringLiteral("at the cell") : r.info.internal() ? QStringLiteral("inside the reader") : QStringLiteral("room"));
    return {};
}

void ThermoLabel::load() {
    QHash<QString, ThermoConfig> all;
    QSettings s;
    const int n = s.beginReadArray(QStringLiteral("thermometers"));
    for (int k = 0; k < n; ++k) {
        s.setArrayIndex(k);
        all[s.value(QStringLiteral("sensor")).toString()] =
            ThermoConfig{s.value(QStringLiteral("name")).toString(), s.value(QStringLiteral("offset")).toDouble(),
                         s.value(QStringLiteral("place")).toString() == QLatin1String("cell"), s.value(QStringLiteral("used"), true).toBool()};
    }
    s.endArray();
    t_->configure(all);
}

void ThermoLabel::refresh() {
    QString text;
    QStringList tip;
    const QVector<ThermoReading> all = t_->readings();
    for (const ThermoReading &r : all) {
        if (!r.used) continue;
        QString c = std::isfinite(r.celsius) ? temperatureText(r.celsius) : QString();
        if (!c.isEmpty() && std::isfinite(r.humidity)) c += QStringLiteral(" · %1 %RH").arg(r.humidity, 0, 'f', 0);
        if (text.isEmpty() && !c.isEmpty()) text = r.info.internal() ? c + QStringLiteral(" inside the reader") : c;
        tip << QStringLiteral("%1 (%2): %3").arg(r.name, place(r.atCell).toLower(), !c.isEmpty() ? c : r.error.isEmpty() ? QStringLiteral("no reading") : r.error);
    }
    if (text.isEmpty() && !tip.isEmpty()) text = QStringLiteral("— °C");
    empty_ = all.isEmpty() ? empty_ + 1 : 0;
    if (empty_ > 4) text = QStringLiteral("No thermometer"), tip << QStringLiteral("No USB thermometer found. Plug it in.");
    setText(text.isEmpty() || empty_ > 4 ? text : QStringLiteral("🌡 ") + text);   // as in LibreDrop
    setToolTip(tip.join('\n'));
    setVisible(!text.isEmpty());
}

QHash<QString, QVariantMap> ThermoLabel::settings() {
    QSettings s;
    QHash<QString, QVariantMap> kept;
    const int n = s.beginReadArray(QStringLiteral("thermometers"));
    for (int k = 0; k < n; ++k) {
        s.setArrayIndex(k);
        QVariantMap m;
        for (const char *f : {"sensor", "name", "offset", "place", "used"}) m[QString::fromLatin1(f)] = s.value(QString::fromLatin1(f));
        kept[m[QStringLiteral("sensor")].toString()] = m;
    }
    s.endArray();
    return kept;
}

void ThermoLabel::keep(const QHash<QString, QVariantMap> &kept) {
    QSettings s;
    s.beginWriteArray(QStringLiteral("thermometers"), int(kept.size()));
    int k = 0;
    for (const QVariantMap &m : kept) {
        s.setArrayIndex(k++);
        for (auto it = m.begin(); it != m.end(); ++it) s.setValue(it.key(), it.value());
    }
    s.endArray();
    load();
    refresh();
}

void ThermoLabel::edit() {
    const QVector<ThermoReading> now = t_->readings();
    if (now.isEmpty()) {
        QMessageBox::information(window(), QStringLiteral("USB thermometer"), QStringLiteral("No USB thermometer found. Plug it in."));
        return;
    }
    QDialog d(window());
    d.setWindowTitle(QStringLiteral("USB thermometer"));
    auto *g = new QGridLayout(&d);
    int c = 0;
    for (const char *h : {"Log", "Name", "Place", "Offset", "USB port"}) g->addWidget(new QLabel(QString::fromLatin1(h), &d), 0, c++);
    struct Line { QCheckBox *used; QLineEdit *name; QComboBox *place; QDoubleSpinBox *offset; };
    QVector<Line> lines;
    QHash<QString, QVariantMap> kept = settings();   // those not plugged in now stay
    for (const ThermoReading &r : now) {
        const QVariantMap m = kept.value(r.info.key);
        Line l{new QCheckBox(&d), new QLineEdit(m.value(QStringLiteral("name")).toString(), &d), new QComboBox(&d), new QDoubleSpinBox(&d)};
        const QString no = QStringLiteral("sensor-%1-").arg(lines.size() + 1);   // names for libreechem-cli
        l.used->setProperty("command", no + QStringLiteral("log")), l.name->setProperty("command", no + QStringLiteral("name"));
        l.place->setProperty("command", no + QStringLiteral("place")), l.offset->setProperty("command", no + QStringLiteral("offset"));
        l.used->setChecked(r.used);
        l.name->setPlaceholderText(r.info.model());
        l.name->ensurePolished();
        l.name->setMinimumWidth(l.name->fontMetrics().horizontalAdvance(r.info.model()) + 48);   // uncut
        l.place->addItems({place(false), place(true)});
        if (r.info.internal()) l.place->removeItem(1);   // the box's own temperature: never the cell's
        l.place->setEnabled(!r.info.internal());
        l.place->setCurrentIndex(r.atCell);
        l.offset->setRange(-20, 20);
        l.offset->setSingleStep(0.1);
        l.offset->setSuffix(QStringLiteral(" °C"));
        l.offset->setValue(m.value(QStringLiteral("offset")).toDouble());
        const int row = g->rowCount();
        g->addWidget(l.used, row, 0);
        g->addWidget(l.name, row, 1);
        g->addWidget(l.place, row, 2);
        g->addWidget(l.offset, row, 3);
        g->addWidget(new QLabel(r.info.port(), &d), row, 4);
        lines << l;
    }
    auto *b = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    connect(b, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(b, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    g->addWidget(b, g->rowCount(), 0, 1, 5);
    if (d.exec() != QDialog::Accepted) return;
    for (int k = 0; k < now.size(); ++k)
        kept[now[k].info.key] = {{QStringLiteral("sensor"), now[k].info.key}, {QStringLiteral("name"), lines[k].name->text().trimmed()},
                                 {QStringLiteral("offset"), lines[k].offset->value()}, {QStringLiteral("used"), lines[k].used->isChecked()},
                                 {QStringLiteral("place"), lines[k].place->currentIndex() ? QStringLiteral("cell") : QStringLiteral("room")}};
    keep(kept);
}
