#pragma once
// A number field that writes its value as a person would: an SI prefix chosen to fit and no trailing zeros
// ("1 MHz", "100 mHz", "10 mV rms", "0 mV", "2.5 µA"), and reads what a person types: "100k", "100 kHz", "1e5",
// "0.1", "100m", "1,5 mV". The value itself stays in the unit the field was made with (setSuffix(" mV") keeps mV),
// so code using value()/setValue() is unchanged. A number typed without a unit is in that unit. Units that take no
// prefix (min, h, %, °C, cm², g) are written with no trailing zeros only.
#include <QDoubleSpinBox>

class SiSpinBox : public QDoubleSpinBox {
    Q_OBJECT
public:
    explicit SiSpinBox(QWidget *parent = nullptr);
    void setSuffix(const QString &suffix);   // " mV", " Hz", " mV rms", " mV/s", " min" ...
    QString unitText() const { return suffix_; }

    QString textFromValue(double value) const override;
    double valueFromText(const QString &text) const override;
    QValidator::State validate(QString &input, int &pos) const override;
    void fixup(QString &input) const override;

    // the value v (in base units, e.g. V) written with a fitting prefix: si(0.0123, "V") = "12.3 mV"
    static QString si(double v, const QString &baseUnit, int significant = 6);

private:
    bool parse(const QString &text, double *out) const;
    QString suffix_;          // as given, with its leading space
    QString base_;            // the unit without prefix ("V", "Hz"); empty: no prefixes
    QString extra_;           // what follows the unit (" rms")
    double scale_ = 1;        // the field's unit in base units (mV: 1e-3)
};
