#pragma once
// Numbers on screen: a value with its uncertainty to the digits that mean something, scientific notation where needed.
#include "core/methods.h"

#include <QString>

QString formatQuantity(const echem::Quantity &q);
QString formatValue(const echem::Quantity &q);   // without the unit
QString superscript(int n);                      // -5 -> ⁻⁵
