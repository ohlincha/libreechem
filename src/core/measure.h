// Measurements as the analysis sees them, read from a Gamry .DTA file, from the text export of Gamry's analysis program
// (core/xytext.h) or from a CSV/text file of columns.
//
// CSV: comma, semicolon or tab separated (decimal comma with semicolons), a header row naming the columns.
//   Impedance: frequency, Z' and Z'' (or -Z''), e.g. "Freq (Hz), Zreal (ohm), Zimag (ohm)", "f/Hz;Re(Z)/Ohm;-Im(Z)/Ohm".
//   Curves: time, potential, current, e.g. "Time (s), E (V), I (mA)"; an optional cycle column.
// Units in the header (mA, µA/uA, nA, mV, kOhm, kHz, h, min) are converted to A, V, ohm, Hz and s.
#pragma once

#include "core/eis.h"

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace echem {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

struct Meta {
    QString path;
    QString title, date, time;
    QString experiment;            // Gamry's TAG (EISPOT, CV, CHRONOA, ...) or "CSV"
    QHash<QString, QString> settings;   // Gamry settings as text
    double areaCm2 = kNaN;         // electrode area from the file (Gamry AREA), NaN unknown
    QStringList assumptions;       // how the file was read where it had to be guessed (shown as notes)
    bool gamry = false;
    bool aborted = false;          // Gamry EXPERIMENTABORTED: stopped before its end
    double setting(const QString &name) const;   // the first number of a setting, NaN if absent
};

struct DtaFile;
Meta metaOf(const DtaFile &d);

// Mean, lowest and highest of a thermometer's readings: made here only, for the file's header, plot, table, report and
// findings, so that one measurement never shows two numbers. Readings count as the file keeps them (0.01 °C); NaN: none
struct TemperatureMean {
    double mean = kNaN, lowest = kNaN, highest = kNaN;   // °C
};
TemperatureMean temperatureMean(const QVector<double> &celsius);
// said when less than 90 % have a reading: ", readings at 3 of 10 points"; else empty
QString coverageText(qsizetype with, qsizetype of, const QString &what = QStringLiteral("points"));
QString temperatureText(double celsius);   // "54.3 °C"
QString temperatureText(const TemperatureMean &m);   // "54.3 °C (53.9 to 54.6)"
// what a sensor can have measured; a vendor file without one holds -328 °C, 0 or the format's largest number
inline bool isTemperature(double celsius) { return celsius > -200 && celsius < 2000; }
// a vendor's column that stands at 0 all the time (-0.01, ...): no sensor either
inline bool noSensor(const TemperatureMean &m) { return !(m.lowest < m.highest) && !(std::abs(m.lowest) >= 0.05); }

struct EisData {
    Meta meta;
    Spectrum s;
    QVector<double> time, idc, vdc;
    QVector<int> range;            // Gamry current range per point (-1 unknown)
    double vacRms = kNaN;          // AC amplitude, V rms
    double zGuess = kNaN;          // Gamry's "estimated Z", ohm
    int lowestRange = -1;          // Gamry IERANGELOWERLIMIT
    int fraPoints = 0, fraOverloads = 0;
    bool noFrequency = false;      // the file holds none: s.freq is the points' rank only (core/xytext.h)
    QVector<double> ocvT, ocvV;    // open-circuit potential before the measurement
};

struct Curve {
    Meta meta;
    QVector<double> t, v, i;       // s, V, A
    QVector<int> cycle;            // 1-based; empty: one
    QVector<int> range;            // Gamry current range per point
    QStringList over;              // Gamry overload flags per point
    double scanRate = kNaN;        // V/s (sweeps)
    QString part;                  // one part of a file, e.g. "20 mV/s" of a file with several scan rates
    double maxCurrent = kNaN;      // A, the "max current" setting; NaN when autoranging (it limits nothing then)
    bool autoRange = false;        // Gamry IERANGEMODE T: the current range follows the current
    int overloaded() const;        // points with a current overload flag
    bool overloadedAt(int k) const;   // this point has one
    // the current range changes at this point (next to it): an overload flag here is the switching transient of one
    // point, not a current beyond what the instrument measures (Gamry's "....ih..i..": I/E, history and ADC flags)
    bool rangeSwitchAt(int k) const;
};

class LoadError : public std::runtime_error {
public:
    explicit LoadError(const QString &m) : std::runtime_error(m.toStdString()) {}
    QString message() const { return QString::fromStdString(what()); }
};

enum class Kind { Unknown, Impedance, Curve };
Kind kindOf(const QString &path);          // by content (Gamry TAG, export title or CSV header)
// throws LoadError; a spectrum without frequencies (EisData::noFrequency) only for those who can use one
enum class Frequencies { Needed, Optional };
EisData loadImpedance(const QString &path, Frequencies f = Frequencies::Needed);
Curve loadCurve(const QString &path);         // throws LoadError

// Gamry current range n (as in its IERange column) spans about 10^(n-12) A full scale (from recorded files:
// range 5 tops out near 100 nA, range 9 near 1 mA).
inline double gamryRangeFullScale(int n) { return n < 0 ? kNaN : std::pow(10.0, n - 12); }

}  // namespace echem
