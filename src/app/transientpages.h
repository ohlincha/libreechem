#pragma once
// The pages for current and potential transients: chronoamperometry, galvanostatic cycling, charge-discharge.
#include "app/pages.h"

QVector<Page *> makeTransientPages(QWidget *parent);
