// SPDX-License-Identifier: GPL-3.0-or-later
#include "pgdialect.h"

#include <QRegularExpression>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace owl::postgres {

namespace {

SqlLexerOptions pgOptions()
{
    SqlLexerOptions o;
    o.dollarQuotes = true;
    o.nestedBlockComments = true;
    o.questionPlaceholders = false; // jsonb ?, ?| and ?& operators
    o.dollarNumberPlaceholders = true;
    o.namedPlaceholders = false; // ::casts and arr[1:2] slices
    return o;
}

bool isWord(QStringView sql, const SqlToken &t, QLatin1StringView word)
{
    return t.type == SqlToken::Type::Word && t.text(sql).compare(word, Qt::CaseInsensitive) == 0;
}

} // namespace

PgDialect::PgDialect()
    : SqlDialect(pgOptions())
{ }

QString PgDialect::quoteLiteral(const Value &value) const
{
    if (value.kind() == ValueKind::Double) {
        const double d = value.toDouble();
        if (std::isnan(d))
            return QStringLiteral("'NaN'::float8");
        if (std::isinf(d))
            return d > 0 ? QStringLiteral("'Infinity'::float8")
                         : QStringLiteral("'-Infinity'::float8");
    }
    return SqlDialect::quoteLiteral(value);
}

StatementClass PgDialect::classify(QStringView statement) const
{
    const StatementClass base = SqlDialect::classify(statement);
    if (base != StatementClass::Read)
        return base;
    // SELECT … INTO new_table (also inside WITH … SELECT) creates a table.
    const QList<SqlToken> tokens = tokenize(statement);
    int depth = 0;
    bool selectSeen = false;
    for (const SqlToken &t : tokens) {
        if (t.type == SqlToken::Type::OpenParen)
            ++depth;
        else if (t.type == SqlToken::Type::CloseParen)
            depth = qMax(0, depth - 1);
        else if (depth == 0 && isWord(statement, t, QLatin1StringView("SELECT")))
            selectSeen = true;
        else if (depth == 0 && selectSeen && isWord(statement, t, QLatin1StringView("INTO")))
            return StatementClass::Ddl;
    }
    return base;
}

bool PgDialect::allowedInTransaction(const QList<QStringView> &leadingWords) const
{
    const auto word = [&leadingWords](qsizetype i, QLatin1StringView w) {
        return i < leadingWords.size() && leadingWords.at(i).compare(w, Qt::CaseInsensitive) == 0;
    };
    const bool concurrently = std::ranges::any_of(leadingWords, [](QStringView w) {
        return w.compare(QLatin1StringView("CONCURRENTLY"), Qt::CaseInsensitive) == 0;
    });
    if (word(0, QLatin1StringView("VACUUM")) || concurrently)
        return false;
    if ((word(0, QLatin1StringView("CREATE")) || word(0, QLatin1StringView("DROP")))
        && (word(1, QLatin1StringView("DATABASE")) || word(1, QLatin1StringView("TABLESPACE"))))
        return false;
    if (word(0, QLatin1StringView("ALTER")) && word(1, QLatin1StringView("SYSTEM")))
        return false;
    if (word(0, QLatin1StringView("REINDEX"))
        && (word(1, QLatin1StringView("DATABASE")) || word(1, QLatin1StringView("SYSTEM"))))
        return false;
    return !(word(0, QLatin1StringView("DISCARD")) && word(1, QLatin1StringView("ALL")));
}

bool PgDialect::opensCompoundBody(const QList<QStringView> &leadingWords) const
{
    Q_UNUSED(leadingWords)
    return false; // PostgreSQL triggers call functions; BEGIN ATOMIC is handled by SqlDialect
}

QString PgDialect::quoteBytes(const QByteArray &bytes) const
{
    return QStringLiteral("'\\x") + QString::fromLatin1(bytes.toHex()) + QStringLiteral("'::bytea");
}

bool PgDialect::qualifiesWith(QStringView kind) const
{
    return kind == kind::Schema;
}

TableEditFeatures PgDialect::tableEditFeatures() const
{
    return {.columns = true,
            .reorder = false,
            .keys = true,
            .foreignKeys = true,
            .checks = true,
            .comments = true};
}

namespace {

// An index part as CREATE INDEX takes it: a column quoted, a column with options (DESC,
// COLLATE…) as it is, an expression in parentheses.
QString indexPart(const PgDialect &dialect, const TableDef &table, const QString &part)
{
    static const QRegularExpression plain(
        uR"(^("[^"]+"|[A-Za-z_][A-Za-z0-9_$]*)(\s+(ASC|DESC|NULLS\s+(FIRST|LAST)|COLLATE\s+\S+|[a-z_][a-z0-9_]*_ops))*$)"_s,
        QRegularExpression::CaseInsensitiveOption);
    QString p = part.trimmed();
    if (table.column(p))
        return dialect.quoteIdentifier(p);
    if (plain.match(p).hasMatch())
        return p;
    return u'(' + p + u')';
}

QString fkAction(const QString &action)
{
    const QString a = action.trimmed().toUpper();
    return a.isEmpty() || a == u"NO ACTION"_s ? QString() : a;
}

} // namespace

Result<DdlPlan> PgDialect::tableChanges(const TableChange &change) const
{
    if (Result<void> ok = checkTableChange(change); !ok)
        return fail(ok.error());
    const TableDef &before = change.before;
    const TableDef &after = change.after;
    const auto unsupported = [](const QString &message) {
        return fail(DbError::Category::Unsupported, message);
    };
    if (after.schema != before.schema)
        return unsupported(QStringLiteral("Moving a table to another schema is not supported."));
    const QString table = quoteIdentifier(before.schema) + u'.' + quoteIdentifier(before.name);
    const auto alter = [&table](const QString &clause) {
        return QStringLiteral("ALTER TABLE %1 %2").arg(table, clause);
    };
    const auto text = [this](const QString &value) {
        return value.isEmpty() ? QStringLiteral("NULL") : quoteLiteral(Value::text(value));
    };

    // Order: existing columns keep theirs, new ones come after all of them.
    QStringList kept;
    bool seenNew = false;
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const QString &origin = change.origins.at(i);
        if (origin.isEmpty()) {
            seenNew = true;
        } else {
            if (seenNew)
                return unsupported(QStringLiteral(
                    "PostgreSQL adds new columns at the end: existing columns can't follow them."));
            kept << origin;
        }
    }
    QStringList keptBefore;
    for (const ColumnDef &c : before.columns) {
        if (change.origins.contains(c.name))
            keptBefore << c.name;
    }
    if (kept != keptBefore)
        return unsupported(QStringLiteral("PostgreSQL can't change the order of columns."));

    DdlPlan plan;
    plan.transactional = true;
    const auto add = [&plan](const QString &sql) {
        plan.steps.append(DdlStep{.sql = sql, .destructive = false, .note = {}});
    };
    const TableObjectChanges objects = tableObjectChanges(change);
    const auto quoteList = [this](const QStringList &names) {
        QStringList out;
        for (const QString &n : names)
            out << quoteIdentifier(n);
        return out.join(u", "_s);
    };
    // Keys and constraints go first (one may need a column about to change), FKs before the
    // keys they could depend on.
    const auto dropConstraint = [&](const QString &name, bool destructive, const QString &note) {
        plan.steps.append(
            DdlStep{.sql = alter(QStringLiteral("DROP CONSTRAINT %1").arg(quoteIdentifier(name))),
                    .destructive = destructive,
                    .note = note});
    };
    const auto readded = [](const auto &added, const QString &name) {
        return std::ranges::any_of(added, [&](const auto &item) { return item.name == name; });
    };
    for (const ForeignKeyDef &fk : objects.dropForeignKeys)
        dropConstraint(fk.name, false, {});
    for (const ConstraintDef &c : objects.dropChecks)
        dropConstraint(c.name, false, {});
    for (const ConstraintDef &u : objects.dropUniques) {
        const bool gone = !readded(objects.addUniques, u.name);
        dropConstraint(
            u.name, gone,
            gone ? QStringLiteral("Drops unique key “%1”: its values may repeat.").arg(u.name)
                 : QString());
    }
    if (!objects.dropPrimary.isEmpty())
        dropConstraint(objects.dropPrimary, !objects.addPrimary,
                       objects.addPrimary
                           ? QString()
                           : QStringLiteral("Drops the primary key: rows are no longer "
                                            "identified by it."));
    for (const IndexDef &i : objects.dropIndexes)
        add(QStringLiteral("DROP INDEX %1.%2")
                .arg(quoteIdentifier(before.schema), quoteIdentifier(i.name)));

    for (const ColumnDef &c : before.columns) {
        if (!change.origins.contains(c.name))
            plan.steps.append(
                DdlStep{.sql = alter(QStringLiteral("DROP COLUMN %1").arg(quoteIdentifier(c.name))),
                        .destructive = true,
                        .note = QStringLiteral("Deletes column “%1” and its values.").arg(c.name)});
    }
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const QString &origin = change.origins.at(i);
        const QString &name = after.columns.at(i).name;
        if (!origin.isEmpty() && origin != name)
            add(alter(QStringLiteral("RENAME COLUMN %1 TO %2")
                          .arg(quoteIdentifier(origin), quoteIdentifier(name))));
    }
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const QString &origin = change.origins.at(i);
        const ColumnDef &now = after.columns.at(i);
        const ColumnDef *was = origin.isEmpty() ? nullptr : before.column(origin);
        if (!was)
            continue;
        const QString column = quoteIdentifier(now.name);
        if (now.autoIncrement != was->autoIncrement || now.generatedExpr != was->generatedExpr)
            return unsupported(
                QStringLiteral("Changing whether “%1” is an identity or generated column is not "
                               "supported yet.")
                    .arg(now.name));
        if (now.collation != was->collation)
            return unsupported(
                QStringLiteral("Changing a column's collation is not supported yet."));
        if (now.type.trimmed().compare(was->type.trimmed(), Qt::CaseInsensitive) != 0)
            add(alter(QStringLiteral("ALTER COLUMN %1 TYPE %2").arg(column, now.type.trimmed())));
        if (now.defaultExpr.trimmed() != was->defaultExpr.trimmed())
            add(alter(now.defaultExpr.trimmed().isEmpty()
                          ? QStringLiteral("ALTER COLUMN %1 DROP DEFAULT").arg(column)
                          : QStringLiteral("ALTER COLUMN %1 SET DEFAULT %2")
                                .arg(column, now.defaultExpr.trimmed())));
        if (now.nullable != was->nullable)
            add(alter(QStringLiteral("ALTER COLUMN %1 %2 NOT NULL")
                          .arg(column, now.nullable ? u"DROP"_s : u"SET"_s)));
    }
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        if (!change.origins.at(i).isEmpty())
            continue;
        const ColumnDef &c = after.columns.at(i);
        QString definition = quoteIdentifier(c.name) + u' ' + c.type.trimmed();
        if (!c.collation.isEmpty())
            definition += QStringLiteral(" COLLATE %1").arg(quoteIdentifier(c.collation));
        if (!c.generatedExpr.isEmpty())
            definition += QStringLiteral(" GENERATED ALWAYS AS (%1) STORED").arg(c.generatedExpr);
        else if (c.autoIncrement)
            definition += QStringLiteral(" GENERATED BY DEFAULT AS IDENTITY");
        else if (!c.defaultExpr.trimmed().isEmpty())
            definition += QStringLiteral(" DEFAULT ") + c.defaultExpr.trimmed();
        if (!c.nullable)
            definition += QStringLiteral(" NOT NULL");
        add(alter(QStringLiteral("ADD COLUMN ") + definition));
    }
    // Keys, indexes, checks and FKs as edited; renames.
    if (objects.addPrimary)
        add(alter(
            after.primaryKeyName.isEmpty()
                ? QStringLiteral("ADD PRIMARY KEY (%1)").arg(quoteList(after.primaryKey))
                : QStringLiteral("ADD CONSTRAINT %1 PRIMARY KEY (%2)")
                      .arg(quoteIdentifier(after.primaryKeyName), quoteList(after.primaryKey))));
    for (const ConstraintDef &u : objects.addUniques)
        add(alter(QStringLiteral("ADD CONSTRAINT %1 UNIQUE (%2)")
                      .arg(quoteIdentifier(u.name), quoteList(u.columns))));
    for (const IndexDef &index : objects.addIndexes) {
        QStringList parts;
        for (const QString &part : index.columns)
            parts << indexPart(*this, after, part);
        QString sql
            = QStringLiteral("CREATE %1INDEX %2 ON %3")
                  .arg(index.unique ? u"UNIQUE "_s : QString(), quoteIdentifier(index.name), table);
        if (!index.method.isEmpty())
            sql += QStringLiteral(" USING %1").arg(index.method.toLower());
        sql += QStringLiteral(" (%1)").arg(parts.join(u", "_s));
        if (!index.predicate.trimmed().isEmpty())
            sql += QStringLiteral(" WHERE %1").arg(index.predicate.trimmed());
        add(sql);
    }
    for (const ConstraintDef &c : objects.addChecks)
        add(alter(QStringLiteral("ADD CONSTRAINT %1 CHECK (%2)")
                      .arg(quoteIdentifier(c.name), c.expression.trimmed())));
    for (const ForeignKeyDef &fk : objects.addForeignKeys) {
        QString sql
            = QStringLiteral("ADD CONSTRAINT %1 FOREIGN KEY (%2) REFERENCES %3.%4 (%5)")
                  .arg(quoteIdentifier(fk.name), quoteList(fk.columns),
                       quoteIdentifier(fk.refSchema.isEmpty() ? before.schema : fk.refSchema),
                       quoteIdentifier(fk.refTable), quoteList(fk.refColumns));
        if (const QString a = fkAction(fk.onUpdate); !a.isEmpty())
            sql += u" ON UPDATE "_s + a;
        if (const QString a = fkAction(fk.onDelete); !a.isEmpty())
            sql += u" ON DELETE "_s + a;
        add(alter(sql));
    }
    QList<TableObjectChanges::Rename> constraintRenames
        = objects.renameUniques + objects.renameForeignKeys + objects.renameChecks;
    if (!objects.renamePrimary.first.isEmpty())
        constraintRenames.prepend(objects.renamePrimary);
    for (const auto &[from, to] : constraintRenames)
        add(alter(QStringLiteral("RENAME CONSTRAINT %1 TO %2")
                      .arg(quoteIdentifier(from), quoteIdentifier(to))));
    for (const auto &[from, to] : objects.renameIndexes)
        add(QStringLiteral("ALTER INDEX %1.%2 RENAME TO %3")
                .arg(quoteIdentifier(before.schema), quoteIdentifier(from), quoteIdentifier(to)));

    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const ColumnDef &c = after.columns.at(i);
        const ColumnDef *was = before.column(change.origins.at(i));
        if (c.comment != (was ? was->comment : QString()))
            add(QStringLiteral("COMMENT ON COLUMN %1.%2 IS %3")
                    .arg(table, quoteIdentifier(c.name), text(c.comment)));
    }
    if (after.comment != before.comment)
        add(QStringLiteral("COMMENT ON TABLE %1 IS %2").arg(table, text(after.comment)));
    if (after.name != before.name)
        add(alter(QStringLiteral("RENAME TO %1").arg(quoteIdentifier(after.name))));
    return plan;
}

} // namespace owl::postgres
