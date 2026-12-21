// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/dialect.h"

#include <QObject>
#include <QString>

#include <functional>

namespace owl::app {

class Session;

// Runs a DDL plan (decision 213) on the session's connection for `database`, as the structure
// and object editors apply their edits: the plan's settings changed and restored around it, its
// steps in order in one transaction when it is transactional, stopping at the first failure (a
// failIfRows step that returns rows fails with its note). Refused while a transaction is open on
// that connection. `done` gets the error ("" when it ran) and the statement that failed, on the
// thread of `context`; it isn't called once `context` is gone. Returns false when the plan
// couldn't start (no session, worker or driver): `done` is not called then.
bool runDdlPlan(Session *session, const QString &database, const DdlPlan &plan, QObject *context,
                std::function<void(const QString &error, const QString &failedSql)> done);

// A script typed by hand (an object editor's DDL tab, decision 254) as a plan: one step per
// statement, in one transaction where the engine's DDL is transactional.
DdlPlan scriptPlan(const IDialect &dialect, const QString &script, bool transactional);

} // namespace owl::app
