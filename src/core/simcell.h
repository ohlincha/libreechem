// The offline simulator: a potentiostat with a cell behind it, fast-forwarded. Each cell is a physical model (not
// recorded data), so that every method can be tried and taught without an instrument:
// - test cell: R + R‖C (a dummy cell)
// - blocking cell: steel | separator + electrolyte | steel (conductivity, MacMullin; oxidation near 4.6 V vs Na for
//   the stability window)
// - sodium cell: Na | separator + electrolyte | Na (Bruce–Vincent): electrolyte resistance, an interface film that keeps
//   growing, concentration polarisation relaxing with the separator's diffusion time
// - redox cell: a 3 mm disc in 1 mM of a reversible one-electron couple (ferrocene-like, E° 0.40 V, D 2.4e-5 cm²/s),
//   diffusion solved numerically, plus double-layer charging and 50 ohm uncompensated resistance (cyclic voltammetry); a
//   potential step past E° gives the Cottrell current (chronoamperometry);
//   pulse voltammetry at the step's concentration (reversible: superposed potential steps), chronocoulometry with 2e-11
//   mol/cm² of adsorbed reactant
// - capacitor: 0.5 F with 2 ohm series resistance and 50 kohm leakage (charge-discharge, self-discharge)
// - resistor: 1 kohm with 20 pF across the leads (instrument check)
// - corroding steel: Butler-Volmer anodic and cathodic reactions (icorr 5 µA/cm², βa 70, βc 120 mV/decade) behind 2 ohm,
//   an open-circuit potential that settles (Tafel, polarisation resistance, corrosion potential, charge transfer)
// - passive alloy: a stainless steel in chloride: passive current, pits that start at the pitting potential, grow, and
//   repassivate below the repassivation potential (cyclic polarisation)
// - rotating disc: 1 mM of a quasi-reversible couple on a 5 mm disc, steady-state currents set by the rotation rate
//   (Levich, Koutecký-Levich)
// - semiconductor: an n-type oxide electrode, space-charge capacitance by the Mott-Schottky law with slight frequency
//   dispersion (Mott-Schottky)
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
    enum Cell { TestCell, BlockingCell, SodiumCell, RedoxCell, CapacitorCell, ResistorCell, CorrodingCell, PassiveCell, RdeCell,
                SemiconductorCell, IntercalationCell };
    static bool validSampleCount(const Step &step);
    explicit SimInstrument(Cell cell, double speed = 100);   // speed: simulated seconds per real second
    QString name() const override;
    bool simulated() const override { return true; }
    bool run(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
             QString *error) override;
    double ocpNow() const;
    // the model, for tests: impedance now; the electrolyte, interface and transference number it was built with
    std::complex<double> impedance(double f) const;
    std::complex<double> impedanceAt(double f, double e) const;   // at the DC potential e (semiconductor; others: as impedance)
    double tPlus() const { return m_tPlus; }
    double age() const { return m_age; }     // s since the cell was assembled (simulated)
    void setSpeed(double s) { m_speed = s; }
    static int rangeFor(double i);           // the current range a reading needs (Gamry's numbering)

private:
    void wait(double simSeconds, const std::atomic_bool &stop);
    double noise(double scale);
    double interfaceR() const;               // grows with age (sodium)
    // the corrosion, rotating-disc and semiconductor cells (simcell.cpp, after run())
    bool runKinetics(const Step &s, double ocp, const std::function<void(const Point &)> &onPoint, const std::atomic_bool &stop,
                     QString *error);
    double kineticCurrent(double e, double rpm, double dt);   // A at electrode potential e (after iR), pits grown over dt
    double m_area = 1;                       // kinetic cells: the run's electrode area, cm² (as written to the file)
    double m_pitArea = 0;                    // passive alloy: active pit area, cm²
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
    double m_vc = 0;                         // V across the capacitor (capacitor cell)
    std::mt19937 m_rng{12345};
    double m_lastV = kNaN;                   // V: the last potential held (the start of a chronocoulometry step)
    double m_tempC = kNaN;                   // °C stated by the spectrum's step (NaN: none; the blocking cell)
    std::vector<double> m_x;                 // intercalation cell: stoichiometry across the film (surface first)
};

}  // namespace echem
