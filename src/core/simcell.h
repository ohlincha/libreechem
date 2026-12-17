// The offline simulator: a potentiostat with a cell behind it, fast-forwarded. Each cell is a physical model (not
// recorded data), so that every method can be tried and taught without an instrument:
// - test cell: R + R‖C (a dummy cell)
// - blocking cell: steel | separator + electrolyte | steel (conductivity, MacMullin; oxidation near 4.6 V vs Na for
//   the stability window)
// - sodium cell: Na | separator + electrolyte | Na (Bruce–Vincent): electrolyte resistance, an interface film that keeps
//   growing, concentration polarisation relaxing with the separator's diffusion time
// - redox cell: a 3 mm disc in 1 mM of a reversible one-electron couple (ferrocene-like, E° 0.40 V, D 2.4e-5 cm²/s),
//   diffusion solved numerically, plus double-layer charging and 50 ohm uncompensated resistance (cyclic voltammetry);
//   pulse voltammetry at the step's concentration (reversible: superposed potential steps), chronocoulometry with 2e-11
//   mol/cm² of adsorbed reactant
// - intercalation cell: a 10.5 µm dense insertion film (5 mg, M 97.87 g/mol, V_M 20.6 cm³/mol, 1 cm²) whose chemical
//   diffusion coefficient varies with the stoichiometry x (GITT, PITT), solved numerically
// Impedance spectra with a stated temperature see the blocking cell holding a polymer electrolyte film (2 kΩ at 25 °C,
// VTF with B 1000 K, T0 200 K).
#pragma once

#include "core/acquire.h"

#include <random>
#include <vector>

namespace echem {

class SimInstrument : public Instrument {
public:
    enum Cell { TestCell, BlockingCell, SodiumCell, RedoxCell, IntercalationCell };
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
    bool runPulse(const Step &s, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop, QString *error);
    bool runCoulometry(const Step &s, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop);
    bool runInsertion(const Step &s, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop);
    double insertionStep(double dt, double current, double surfaceV);   // advances m_x; returns the current or the potential
    Cell m_cell;
    double m_speed;
    double m_age = 0;                        // s
    double m_tPlus = 0.45;
    double m_film = 0;                       // interface growth so far (fraction of kRi0)
    double m_charge = 0;                     // C plated/stripped so far
    double m_current = 0;                    // A flowing while the clock runs (conditioning)
    std::mt19937 m_rng{12345};
    double m_lastV = kNaN;                   // V: the last potential held (the start of a chronocoulometry step)
    double m_tempC = kNaN;                   // °C stated by the spectrum's step (NaN: none; the blocking cell)
    std::vector<double> m_x;                 // intercalation cell: stoichiometry across the film (surface first)
};

}  // namespace echem
