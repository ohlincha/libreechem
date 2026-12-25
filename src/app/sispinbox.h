#pragma once
// A number field that writes its value as a person would: an SI prefix chosen to fit and no trailing zeros
// ("1 MHz", "100 mHz", "10 mV rms", "0 mV", "2.5 µA"), and reads what a person types: "100k", "100 kHz", "1e5",
// "0.1", "100m", "1,5 mV". The value itself stays in the unit the field was made with (setSuffix(" mV") keeps mV),
// so code using value()/setValue() is unchanged. A number typed without a unit is in that unit. Units that take no
// prefix (min, h, %, °C, cm², g) are written with no trailing zeros only.
// Durations (fields in h, min or s) are written "8 h 0 min", "1 min 30 s" and read so, too: "8 h", "90 s"; a bare number is
// in the unit of the field.
#include <QDoubleSpinBox>
#include <cmath>

class SiSpinBox : public QDoubleSpinBox {
    Q_OBJECT
public:
    explicit SiSpinBox(QWidget *parent = nullptr);
    void setSuffix(const QString &suffix);   // " mV", " Hz", " mV rms", " mV/s", " min" ...
    QString unitText() const { return suffix_; }
    // what the text being typed means and what is wrong with it ("= 1 mHz", "1 MHz is above the maximum 100 kHz: did you
    // mean 1 mHz?"); empty when nothing is typed. Shown under the field while typing, kept after a refused entry, and
    // reported over the remote (property "warning")
    QString warning() const { return warning_; }
    // the range a sensible value lies in (inside the limits); outside it the field warns but accepts
    // as if typed (remote control): the reading and warning a person would get; true when the value was taken
    bool typeText(const QString &text);
    void setPlausible(double lo, double hi) { plausibleLo_ = lo, plausibleHi_ = hi; }

    QString textFromValue(double value) const override;
    double valueFromText(const QString &text) const override;
    QValidator::State validate(QString &input, int &pos) const override;
    void fixup(QString &input) const override;

    // the value v (in base units, e.g. V) written with a fitting prefix: si(0.0123, "V") = "12.3 mV"
    static QString si(double v, const QString &baseUnit, int significant = 6);

protected:
    void focusOutEvent(QFocusEvent *e) override;

private:
    void hint(const QString &text);
    double plausibleLo_ = NAN, plausibleHi_ = NAN;
    QString warning_;
    bool parse(const QString &text, double *out) const;
    QString suffix_;          // as given, with its leading space
    QString base_;            // the unit without prefix ("V", "Hz"); empty: no prefixes
    QString extra_;           // what follows the unit (" rms")
    double timeUnit_ = 0;     // a duration: the field's unit in seconds; 0: no duration
    double scale_ = 1;        // the field's unit in base units (mV: 1e-3)
};
