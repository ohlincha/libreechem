#pragma once
// The pages for corrosion and electrode kinetics: corrosion (Tafel, polarisation resistance, cyclic polarisation,
// corrosion potential), rotating disc (Levich, Koutecký–Levich), Mott–Schottky, charge transfer (exchange current).
#include "app/pages.h"

QVector<Page *> makeCorrosionPages(QWidget *parent);
