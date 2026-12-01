#pragma once
#include <QString>

// The one place the organiser moves or copies a file on disk.
// Contract: docs/spec/organise.md, O-EXECUTE.
namespace linuxbee::organise {

// Moves or copies one file. Never overwrites: fails if `target` exists.
// Returns an empty text on success, otherwise what went wrong; on failure
// the source is intact and no partial target is left.
QString transferFile(const QString &source, const QString &target, bool move);

struct TransferIo;

// O-REPLACED: moves the file at `from` to `to` (the set-aside, and its put-back) on one disk: the
// never-replacing rename, or on EINVAL a second name and then the first taken away. Never a
// copy, never a rename that could replace. Empty on success, otherwise the reason; on failure
// both names are as they were.
QString setAsideRename(const TransferIo &io, const QString &from, const QString &to);

}
