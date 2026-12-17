// Measurements as the analysis sees them, read from a Gamry .DTA file or from a CSV/text file of columns.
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

struct EisData {
    Meta meta;
    Spectrum s;
    QVector<double> time, idc, vdc;
    QVector<int> range;            // Gamry current range per point (-1 unknown)
    double vacRms = kNaN;          // AC amplitude, V rms
    double zGuess = kNaN;          // Gamry's "estimated Z", ohm
    int lowestRange = -1;          // Gamry IERANGELOWERLIMIT
    int fraPoints = 0, fraOverloads = 0;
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
Kind kindOf(const QString &path);          // by content (Gamry TAG or CSV header)
EisData loadImpedance(const QString &path);   // throws LoadError
Curve loadCurve(const QString &path);         // throws LoadError

// Gamry current range n (as in its IERange column) spans about 10^(n-12) A full scale (from the lab's files:
// range 5 tops out near 100 nA, range 9 near 1 mA).
inline double gamryRangeFullScale(int n) { return n < 0 ? kNaN : std::pow(10.0, n - 12); }

}  // namespace echem
