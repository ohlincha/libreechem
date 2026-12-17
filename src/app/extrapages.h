#pragma once
// The pages of the physical-electrochemistry and battery-material analyses: distribution of relaxation times,
// double-layer capacitance (ECSA), electron-transfer rate (Nicholson, Laviron), chronocoulometry (Anson), pulse
// voltammetry (DPV/SWV, calibration), GITT/PITT, conductivity against temperature. Core in drt.*, voltammetry.*,
// coulometry.*, gitt.*, arrhenius.*; their sequences in sequence.cpp extraSequence (pages 9-15 in the window's order).
#include "app/pages.h"

QVector<Page *> makeExtraPages(QWidget *parent);
