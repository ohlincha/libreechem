// A method as a sequence of steps: what Set up edits, Measure runs, and Results analyses. Each built-in method knows
// which of its steps' files go into the analysis, and which simulated cell shows it.
#pragma once

#include "core/acquire.h"
#include "core/simcell.h"

namespace echem {

// LibreEchem's method pages, in the window's order (Sequence::page), in groups: impedance and transport, voltammetry
// and steps, batteries, corrosion and kinetics, calibration
enum PageId {
    PageImpedance = 0, PageDrt, PageConductivity, PageArrhenius, PageMacMullin, PageTransference, PageWindow,
    PageCv, PageCdl, PageElectronTransfer, PagePulse, PageChrono, PageChronocoulometry,
    PageGalvanostatic, PageChargeDischarge, PageGitt,
    PageCorrosion, PageRde, PageMottSchottky, PageChargeTransfer,
    PageCellConstant, PageInstrument, PageCount
};
// the help topic of each page (the page's helpTopic(); makePages orders the pages by it) and its group's name
QString pageTopic(int page);
int legacyPage(int index);
QString pageGroup(int page);
int pageOfTopic(const QString &topic);   // -1: none

struct SequenceStep {
    Step step;
    bool analysed = false;    // its file goes into the analysis (in the order of the analysed steps)
    double eisEveryS = 0;     // Hold: a spectrum at the same potential every this many s (0: none)
    bool untilSteady = false; // Hold with spectra: end once t₊ estimated from the last two spectra agrees (duration = at most)
    double stableIfPct = 0;   // Current (conditioning): after each round a spectrum; repeat until the cell's resistance
    int maxRounds = 1;        //   changes less than this (%) between rounds, at most maxRounds rounds (0: one round)
    // conditioning in rounds: a reversing current with a steadiness target (a current that never reverses has no rounds)
    bool inRounds() const { return step.kind == Technique::Current && step.reverseS > 0 && stableIfPct > 0; }
};

struct Sequence {
    int page = -1;            // the analysis page that takes the files (-1: none)
    QString name;
    QVector<SequenceStep> steps;
    SimInstrument::Cell simCell = SimInstrument::TestCell;
    QString topic;            // not empty: the analysis page is the one with this help topic (page is then -1)
    double expectedSeconds() const;   // the time the steps take (the longest a rest may last)
};

// the built-in sequence for an analysis page (pages in the window's order), or for a single technique (page -1)
Sequence defaultSequence(int page);
Sequence singleTechnique(Technique t);
// corrosion and electrode kinetics (corrosionseq.cpp): key tafel, lpr, cycpol, corpot, rde, mottschottky, kinetics
Sequence kineticsSequence(const QString &key);
QStringList kineticsKeys();
// the checks before Start for those sequences (by topic): lines that pass and warnings
void kineticsChecks(const Sequence &s, QStringList *ok, QStringList *warn);
// the analyses added in 0.7 (PageDrt ... PageArrhenius); false for other pages
bool extraSequence(int page, Sequence *out);
// one line describing a step's settings, e.g. "1 MHz → 0.1 Hz · 10 points/decade · 10 mV rms · at OCP"
QString stepSummary(const SequenceStep &s);
// a short label of the technique: OCP, EIS, CA, CP, CV, LSV
QString techniqueTag(const Step &s);
// "4 h", "42 min", "30 s"
QString duration(double s);
// "1 MHz", "0.1 Hz", "10 mV", "10 µA"
QString engineering(double v, const QString &unit, int digits = 3);

// a file name for step k of a sequence ("02 Spectrum before.DTA")
QString stepFileName(int k, const SequenceStep &s);

}  // namespace echem
