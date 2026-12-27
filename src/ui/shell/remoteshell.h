#pragma once
#include <QObject>
#include <QSettings>
#include <QString>

#include <memory>

#include "remote/servers.h"

// Puts the Navidrome servers in the window: a node for each in the navigator, their catalogues as
// the node's tracks, a sync at start and on View > Refresh, and the window's write commands kept
// off remote tracks. Contract: docs/spec/remote.md (RM-NODES, RM-WINDOW). Nothing here plays (N-5).
namespace linuxbee::remote {
class Reach;
}

namespace linuxbee::ui {

class LibraryShell;

class RemoteShell : public QObject {
    Q_OBJECT
public:
    // Each server's catalogue is `<dataFolder>/remote/<server key>/remote.db`. Nothing handed in is
    // owned; all of it must outlive the shell.
    RemoteShell(LibraryShell *shell, QSettings *settings, remote::KeyStore *keys,
        const QString &dataFolder, QObject *parent = nullptr);
    ~RemoteShell() override;
    void syncAll(); // RM-NODES: every server, in the background; synced() after each
    QString lastMessage() const; // the last words this shell put in the status bar
    // RM-WINDOW (D40), for tests and timing; nothing decides by it: how many times a whole
    // catalogue was read (its songs) since the shell was made.
    int catalogueReads() const;
    void setTimeoutMs(int ms); // for tests: RM-TIMEOUT of each sync
    void setHeldRetryMs(int ms); // for tests: RM-HELD, between two looks at a held file: 30 s
    // RM-REACH (N-9d): told what each check and sync found, before synced(); and when it says a
    // server is back, a sync that got no answer is made again. Not owned; set once, and outlives
    // this.
    void setReach(remote::Reach *reach);

signals:
    void synced(const QString &serverKey, bool completed);

private:
    struct Private;
    std::unique_ptr<Private> d;
};

}
