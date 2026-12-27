#pragma once
#include <QObject>
#include <QString>

#include "remote/remote.h"

// LOCKED (N-9d). Which servers did not answer last, and the trying again: one light request a
// minute, to those only. Contract: docs/spec/remote.md (RM-REACH). On the owner's thread; nothing
// here is kept over a start.
namespace linuxbee::remote {

class Reach : public QObject {
    Q_OBJECT
public:
    explicit Reach(QObject *parent = nullptr);
    ~Reach() override;

    // RM-PLAY's snapshot. A server not in it is forgotten and tried no more; one whose address or
    // key changed begins anew, as reached. One that is as it was keeps its state and its wait.
    void setServers(const QList<Server> &servers);
    void setEveryMs(int ms); // between two tries: 60 s unless set
    void setTimeoutMs(int ms); // RM-TIMEOUT of a try: 10 s unless set

    // What a sync, a check or a send found. Of a server not in the snapshot: nothing.
    void noAnswer(const QString &serverKey);
    void answered(const QString &serverKey, bool keyRefused = false);

    // True once a request of this run got no answer, until one gets an answer. Never before
    // anything was tried.
    bool notReached(const QString &serverKey) const;

signals:
    void changed(const QString &serverKey, bool notReached); // only when it does
    // It did not answer before, and does now, and takes the key: what waited for it may go.
    void back(const QString &serverKey);
    // It refuses the key, the first time that is heard, whether it answered before or not (RM-AUTH;
    // N-7c): nothing more is to be asked of it.
    void keyRefused(const QString &serverKey);

private:
    struct Private;
    Private *d;
};

}
