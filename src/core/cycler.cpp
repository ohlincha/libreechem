#include "cycler.h"

namespace echem {

bool isCharge(CycStep s) {
    switch (s) {
    case CycStep::CcCharge:
    case CycStep::CvCharge:
    case CycStep::CccvCharge:
    case CycStep::CpCharge: return true;
    default: return false;
    }
}

bool isDischarge(CycStep s) {
    switch (s) {
    case CycStep::CcDischarge:
    case CycStep::CvDischarge:
    case CycStep::CccvDischarge:
    case CycStep::CpDischarge:
    case CycStep::CrDischarge: return true;
    default: return false;
    }
}

QString stepName(CycStep s) {
    switch (s) {
    case CycStep::Rest: return QStringLiteral("Rest");
    case CycStep::CcCharge: return QStringLiteral("CC charge");
    case CycStep::CcDischarge: return QStringLiteral("CC discharge");
    case CycStep::CvCharge: return QStringLiteral("CV charge");
    case CycStep::CvDischarge: return QStringLiteral("CV discharge");
    case CycStep::CccvCharge: return QStringLiteral("CCCV charge");
    case CycStep::CccvDischarge: return QStringLiteral("CCCV discharge");
    case CycStep::CpCharge: return QStringLiteral("CP charge");
    case CycStep::CpDischarge: return QStringLiteral("CP discharge");
    case CycStep::CrDischarge: return QStringLiteral("CR discharge");
    case CycStep::Pulse: return QStringLiteral("Pulse");
    case CycStep::Ocv: return QStringLiteral("OCV");
    case CycStep::Pause: return QStringLiteral("Pause");
    case CycStep::Other: break;
    }
    return QStringLiteral("Other");
}

}  // namespace echem
