// SPDX-License-Identifier: GPL-3.0-or-later
#include "ddlrun.h"

#include "owl/core/connectionworker.h"
#include "owl/core/driver.h"
#include "session.h"

#include <QCoreApplication>
#include <QPointer>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

QString tr(const char *text)
{
    return QCoreApplication::translate("DdlRun", text);
}

// Runs the plan on `c`; returns the error and sets `failedSql` to the step that failed.
QString run(IConnection *c, const DdlPlan &plan, const QString &begin, const ExecOptions &options,
            QString &failedSql)
{
    QString error;
    // Runs `sql`; `firstValue` gets the first row's first value, `hasRows` whether there was one.
    // `display`: what the Log shows of it ("" for `sql`).
    const auto exec = [&](const QString &sql, StatementOrigin origin, QString *firstValue = nullptr,
                          bool *hasRows = nullptr, const QString &display = {}) -> bool {
        Result<std::unique_ptr<IResultCursor>> r
            = c->execute({.sql = sql, .params = {}, .origin = origin, .display = display}, options);
        if (!r) {
            error = r.error().message;
            return false;
        }
        if (firstValue || hasRows) {
            Result<RowBatch> batch = (*r)->fetch(1);
            if (!batch) {
                error = batch.error().message;
                (*r)->close();
                return false;
            }
            const bool any = batch->rowCount() > 0 && batch->columnCount > 0;
            if (hasRows)
                *hasRows = any;
            if (firstValue && any) {
                const Value &v = batch->at(0, 0);
                *firstValue = v.kind() == ValueKind::Int ? QString::number(v.toInt()) : v.toText();
            }
        }
        (*r)->close();
        return true;
    };
    if (!c)
        return tr("Not connected");
    if (c->txState() != TxState::Idle)
        return tr("A transaction is open on this database's connection (the data tab): commit or "
                  "roll it back first.");
    QStringList restores;
    bool ok = true;
    for (const DdlSetting &setting : plan.settings) {
        QString value;
        ok = exec(setting.read, StatementOrigin::Internal, &value);
        if (ok && value.isEmpty()) {
            error = tr("“%1” returned nothing.").arg(setting.read);
            ok = false;
        }
        if (!ok || !exec(setting.set, StatementOrigin::User)) {
            ok = false;
            break;
        }
        restores.prepend(setting.restore.arg(value));
    }
    if (ok && (!plan.transactional || exec(begin, StatementOrigin::Internal))) {
        for (const DdlStep &step : plan.steps) {
            bool rows = false;
            ok = exec(step.sql, StatementOrigin::User, nullptr, step.failIfRows ? &rows : nullptr,
                      step.display);
            if (ok && rows) {
                error = step.note;
                ok = false;
            }
            if (!ok) {
                failedSql = step.shown();
                break;
            }
        }
        if (plan.transactional) {
            if (ok) {
                ok = exec(u"COMMIT"_s, StatementOrigin::Internal);
            } else {
                const QString failed = error;
                exec(u"ROLLBACK"_s, StatementOrigin::Internal);
                error = failed;
            }
        }
    }
    const QString failed = error;
    for (const QString &restore : restores)
        exec(restore, StatementOrigin::Internal);
    return failed;
}

} // namespace

bool runDdlPlan(Session *session, const QString &database, const DdlPlan &plan, QObject *context,
                std::function<void(const QString &error, const QString &failedSql)> done)
{
    ConnectionWorker *worker = session ? session->workerFor(database) : nullptr;
    if (!worker || !session->driver() || !context)
        return false;
    const QString begin = session->driver()->dialect().beginTransactionSql();
    const ExecOptions options = session->defaultExecOptions();
    QPointer<QObject> target(context);
    worker->runTask([target, worker, plan, begin, options, done = std::move(done)](IConnection *c) {
        QString failedSql;
        const QString error = run(c, plan, begin, options, failedSql);
        QMetaObject::invokeMethod(
            worker,
            [target, error, failedSql, done] {
                if (target)
                    done(error, failedSql);
            },
            Qt::QueuedConnection);
    });
    return true;
}

DdlPlan scriptPlan(const IDialect &dialect, const QString &script, bool transactional)
{
    DdlPlan plan;
    plan.transactional = transactional;
    for (const StatementSpan &span : dialect.split(script)) {
        const QString sql = script.mid(span.start, span.length).trimmed();
        if (sql.isEmpty() || sql == u";")
            continue;
        DdlStep step;
        step.sql = sql.endsWith(u';') ? sql.chopped(1).trimmed() : sql;
        if (!step.sql.isEmpty())
            plan.steps << step;
    }
    return plan;
}

} // namespace owl::app
