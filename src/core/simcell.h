// The offline simulator: a potentiostat with a cell behind it, fast-forwarded. Each cell is a physical model (not
// recorded data), so that every method can be tried and taught without an instrument:
// - test cell: R + R‖C (a dummy cell)
// - blocking cell: steel | separator + electrolyte | steel (conductivity, MacMullin; oxidation near 4.6 V vs Na for
//   the stability window)
// - sodium cell: Na | separator + electrolyte | Na (Bruce–Vincent): electrolyte resistance, an interface film that keeps
//   growing, concentration polarisation relaxing with the separator's diffusion time
// - redox cell: a 3 mm disc in 1 mM of a reversible one-electron couple (ferrocene-like, E° 0.40 V, D 2.4e-5 cm²/s),
//   diffusion solved numerically, plus double-layer charging and 50 ohm uncompensated resistance (cyclic voltammetry); a
//   potential step past E° gives the Cottrell current (chronoamperometry)
// - capacitor: 0.5 F with 2 ohm series resistance and 50 kohm leakage (charge-discharge, self-discharge)
// - resistor: 1 kohm with 20 pF across the leads (instrument check)
#pragma once

#include "core/acquire.h"

#include <random>

namespace echem {

class SimInstrument : public Instrument {
public:
    enum Cell { TestCell, BlockingCell, SodiumCell, RedoxCell, CapacitorCell, ResistorCell };
    explicit SimInstrument(Cell cell, double speed = 100);   // speed: simulated seconds per real second
    QString name() const override;
    bool simulated() const override { return true; }
    bool run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
             QString *error) override;
    double ocpNow() const;
    // the model, for tests: impedance now; the electrolyte, interface and transference number it was built with
    std::complex<double> impedance(double f) const;
    double tPlus() const { return m_tPlus; }
    double age() const { return m_age; }     // s since the cell was assembled (simulated)
    void setSpeed(double s) { m_speed = s; }
    static int rangeFor(double i);           // the current range a reading needs (Gamry's numbering)

private:
    void wait(double simSeconds, const std::atomic_bool &stop);
    double noise(double scale);
    double interfaceR() const;               // grows with age (sodium)
    Cell m_cell;
    double m_speed;
    double m_age = 0;                        // s
    double m_tPlus = 0.45;
    double m_film = 0;                       // interface growth so far (fraction of kRi0)
    double m_charge = 0;                     // C plated/stripped so far
    double m_current = 0;                    // A flowing while the clock runs (conditioning)
    double m_vc = 0;                         // V across the capacitor (capacitor cell)
    std::mt19937 m_rng{12345};
};

}  // namespace echem
