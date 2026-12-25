#pragma once
// The USB thermometer in the window: the reading in the status bar and the dialog with name, place and offset per
// sensor. Used by both programs, each with its own settings.
#include "core/acquire.h"
#include "core/thermometer.h"

#include <QHash>
#include <QLabel>
#include <QVariantMap>
#include <memory>

class ThermoLabel : public QLabel {
public:
    explicit ThermoLabel(QWidget *parent = nullptr);
    void setSimulated(bool on);
    void setLog(std::shared_ptr<echem::TemperatureLog> log);   // every reading goes there too (null: none)
    bool logging() const;
    std::function<QVector<echem::TempSensor>()> source() const;   // for the measurement's thread
    QString now() const;   // "now 54.2 °C, at the cell"; empty without a reading
    void edit();   // the dialog
    void refresh();
    QVector<echem::ThermoReading> readings() const { return t_->readings(); }
    static QHash<QString, QVariantMap> settings();             // per sensor: name, offset, place ("cell", "room"), used
    void keep(const QHash<QString, QVariantMap> &settings);   // saved and used at once
    static QString place(bool atCell) { return atCell ? QStringLiteral("At the cell") : QStringLiteral("In the room"); }

private:
    struct Sink {
        std::mutex mx;
        std::shared_ptr<echem::TemperatureLog> log;
    };
    void open();
    void load();
    std::shared_ptr<echem::Thermometer> t_;
    std::shared_ptr<Sink> sink_ = std::make_shared<Sink>();
    bool simulated_ = false;
    int empty_ = 0;   // looks in a row that found no thermometer: said after some seconds, not while it is still looking
};
