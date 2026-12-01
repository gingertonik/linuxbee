#pragma once
#include <QString>

namespace linuxbee {
struct ScanReport;
struct StartLeftovers;
}

namespace linuxbee::ui {

// SH-SCAN-DETAILS: the scan's tooltip, the paths behind its line.
QString scanDetails(const ScanReport &report);

// L-OPEN-LEFTOVERS (fix-u2c): the start line's tooltip: the step's whole line when one ran, then
// the paths behind the start line, by the rules of SH-SCAN-DETAILS.
QString startDetails(const QString &stepNotice, const StartLeftovers &left);

// SH-SCAN-DETAILS (fix-u2c): the width, in px at the tooltip's font, a line is fitted to.
int detailsWidth();

}
