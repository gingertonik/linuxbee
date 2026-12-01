#include "shell/details.h"

#include "library/startleftovers.h"

namespace linuxbee::ui {

// fix-u2c (the stub: as today).
QString startDetails(const QString &stepNotice, const StartLeftovers &left)
{
    Q_UNUSED(left);
    return stepNotice;
}

int detailsWidth()
{
    return 900;
}

}
