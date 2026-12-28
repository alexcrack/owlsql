// SPDX-License-Identifier: GPL-3.0-or-later
#include "pgdialect.h"

#include "owl/core/completion.h"

#include <QCryptographicHash>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <tuple>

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

QString quoteList(const PgDialect &dialect, const QStringList &names)
{
    QStringList out;
    for (const QString &n : names)
        out << dialect.quoteIdentifier(n);
    return out.join(u", "_s);
}

// A column as CREATE TABLE and ADD COLUMN take it.
QString columnDefinition(const PgDialect &dialect, const ColumnDef &c)
{
    QString definition = dialect.quoteIdentifier(c.name) + u' ' + c.type.trimmed();
    if (!c.collation.isEmpty())
        definition += QStringLiteral(" COLLATE %1").arg(dialect.quoteIdentifier(c.collation));
    if (!c.generatedExpr.isEmpty())
        definition += QStringLiteral(" GENERATED ALWAYS AS (%1) STORED").arg(c.generatedExpr);
    else if (c.autoIncrement)
        definition += QStringLiteral(" GENERATED BY DEFAULT AS IDENTITY");
    else if (!c.defaultExpr.trimmed().isEmpty())
        definition += QStringLiteral(" DEFAULT ") + c.defaultExpr.trimmed();
    if (!c.nullable)
        definition += QStringLiteral(" NOT NULL");
    return definition;
}

// Table constraints as CREATE TABLE lists them and ADD takes them.
QString primaryKeyClause(const PgDialect &dialect, const TableDef &table)
{
    const QString key
        = QStringLiteral("PRIMARY KEY (%1)").arg(quoteList(dialect, table.primaryKey));
    return table.primaryKeyName.isEmpty()
        ? key
        : QStringLiteral("CONSTRAINT %1 ").arg(dialect.quoteIdentifier(table.primaryKeyName)) + key;
}

QString uniqueClause(const PgDialect &dialect, const ConstraintDef &u)
{
    return QStringLiteral("CONSTRAINT %1 UNIQUE (%2)")
        .arg(dialect.quoteIdentifier(u.name), quoteList(dialect, u.columns));
}

QString checkClause(const PgDialect &dialect, const ConstraintDef &c)
{
    return QStringLiteral("CONSTRAINT %1 CHECK (%2)")
        .arg(dialect.quoteIdentifier(c.name), c.expression.trimmed());
}

QString foreignKeyClause(const PgDialect &dialect, const ForeignKeyDef &fk, const QString &schema)
{
    QString sql = QStringLiteral("CONSTRAINT %1 FOREIGN KEY (%2) REFERENCES %3.%4 (%5)")
                      .arg(dialect.quoteIdentifier(fk.name), quoteList(dialect, fk.columns),
                           dialect.quoteIdentifier(fk.refSchema.isEmpty() ? schema : fk.refSchema),
                           dialect.quoteIdentifier(fk.refTable), quoteList(dialect, fk.refColumns));
    if (const QString a = fkAction(fk.onUpdate); !a.isEmpty())
        sql += u" ON UPDATE "_s + a;
    if (const QString a = fkAction(fk.onDelete); !a.isEmpty())
        sql += u" ON DELETE "_s + a;
    return sql;
}

QString createIndexSql(const PgDialect &dialect, const TableDef &table, const IndexDef &index,
                       const QString &qualifiedTable)
{
    QStringList parts;
    for (const QString &part : index.columns)
        parts << indexPart(dialect, table, part);
    QString sql = QStringLiteral("CREATE %1INDEX %2 ON %3")
                      .arg(index.unique ? u"UNIQUE "_s : QString(),
                           dialect.quoteIdentifier(index.name), qualifiedTable);
    if (!index.method.isEmpty())
        sql += QStringLiteral(" USING %1").arg(index.method.toLower());
    sql += QStringLiteral(" (%1)").arg(parts.join(u", "_s));
    if (!index.predicate.trimmed().isEmpty())
        sql += QStringLiteral(" WHERE %1").arg(index.predicate.trimmed());
    return sql;
}

QString commentText(const PgDialect &dialect, const QString &value)
{
    return value.isEmpty() ? QStringLiteral("NULL") : dialect.quoteLiteral(Value::text(value));
}

// A new table (decision 216): one CREATE TABLE with its keys, checks and foreign keys, then its
// indexes and comments, in one transaction.
DdlPlan createTable(const PgDialect &dialect, const TableDef &after)
{
    const QString table
        = dialect.quoteIdentifier(after.schema) + u'.' + dialect.quoteIdentifier(after.name);
    QStringList lines;
    for (const ColumnDef &c : after.columns)
        lines << columnDefinition(dialect, c);
    if (!after.primaryKey.isEmpty())
        lines << primaryKeyClause(dialect, after);
    for (const ConstraintDef &u : after.uniques)
        lines << uniqueClause(dialect, u);
    for (const ConstraintDef &c : after.checks)
        lines << checkClause(dialect, c);
    for (const ForeignKeyDef &fk : after.foreignKeys)
        lines << foreignKeyClause(dialect, fk, after.schema);
    DdlPlan plan;
    plan.transactional = true;
    const auto add = [&plan](const QString &sql) {
        plan.steps.append(
            DdlStep{.sql = sql, .destructive = false, .note = {}, .failIfRows = false});
    };
    add(QStringLiteral("CREATE TABLE %1 (\n    %2\n)").arg(table, lines.join(u",\n    "_s)));
    for (const IndexDef &index : after.indexes) {
        if (!after.isConstraintIndex(index))
            add(createIndexSql(dialect, after, index, table));
    }
    if (!after.comment.isEmpty())
        add(QStringLiteral("COMMENT ON TABLE %1 IS %2")
                .arg(table, commentText(dialect, after.comment)));
    for (const ColumnDef &c : after.columns) {
        if (!c.comment.isEmpty())
            add(QStringLiteral("COMMENT ON COLUMN %1.%2 IS %3")
                    .arg(table, dialect.quoteIdentifier(c.name), commentText(dialect, c.comment)));
    }
    return plan;
}

} // namespace

Result<DdlPlan> PgDialect::tableChanges(const TableChange &change) const
{
    if (Result<void> ok = checkTableChange(change); !ok)
        return fail(ok.error());
    const TableDef &before = change.before;
    const TableDef &after = change.after;
    if (change.creates())
        return createTable(*this, after);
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
        return commentText(*this, value);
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
        const QString definition = columnDefinition(*this, c);
        add(alter(QStringLiteral("ADD COLUMN ") + definition));
    }
    // Keys, indexes, checks and FKs as edited; renames.
    if (objects.addPrimary)
        add(alter(u"ADD "_s + primaryKeyClause(*this, after)));
    for (const ConstraintDef &u : objects.addUniques)
        add(alter(u"ADD "_s + uniqueClause(*this, u)));
    for (const IndexDef &index : objects.addIndexes)
        add(createIndexSql(*this, after, index, table));
    for (const ConstraintDef &c : objects.addChecks)
        add(alter(u"ADD "_s + checkClause(*this, c)));
    for (const ForeignKeyDef &fk : objects.addForeignKeys)
        add(alter(u"ADD "_s + foreignKeyClause(*this, fk, before.schema)));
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

ObjectEditFeatures PgDialect::objectEditFeatures() const
{
    return {.dropCascade = true,
            .views = true,
            .viewComments = true,
            .checkOption = true,
            .securityBarrier = true,
            .securityInvoker = true,
            .algorithm = false,
            .definer = false,
            .replaceView = true,
            .materializedViews = true,
            .routines = true,
            .routineOptions = true,
            .routineCharacteristics = false,
            .replaceRoutine = true,
            .routineRename = true,
            .routineOverloads = true,
            .triggers = true,
            .triggerFunction = true,
            .triggerEvents = true,
            .triggerTruncate = true,
            .triggerStatements = true,
            .triggerWhen = true,
            .triggerColumns = true,
            .triggerEnable = true,
            .triggerTransitionTables = true,
            .triggerComments = true,
            .triggerOrder = false,
            .triggerDefiner = false,
            .triggerRename = true,
            .events = false,
            .triggerInsteadOf = true,
            .sequences = true,
            .sequenceTypes = true,
            .sequenceOwner = true,
            .types = true,
            .extensions = true,
            .roles = true};
}

namespace {

// A step that only runs `sql`.
DdlStep step(const QString &sql)
{
    return DdlStep{.sql = sql, .destructive = false, .note = {}, .failIfRows = false};
}

// CREATE [OR REPLACE] VIEW with its column list, options, query and check option.
QString createView(const PgDialect &dialect, const ViewDef &v, bool orReplace)
{
    QString sql = QStringLiteral("CREATE %1VIEW %2.%3")
                      .arg(orReplace ? QStringLiteral("OR REPLACE ") : QString(),
                           dialect.quoteIdentifier(v.schema), dialect.quoteIdentifier(v.name));
    if (!v.columnNames.isEmpty())
        sql += QStringLiteral(" (%1)").arg(quoteList(dialect, v.columnNames));
    QStringList options;
    if (v.securityBarrier)
        options << QStringLiteral("security_barrier = true");
    if (v.securityInvoker)
        options << QStringLiteral("security_invoker = true");
    if (!options.isEmpty())
        sql += QStringLiteral(" WITH (%1)").arg(options.join(QStringLiteral(", ")));
    QString query = v.query.trimmed();
    while (query.endsWith(u';'))
        query = query.chopped(1).trimmed();
    sql += QStringLiteral(" AS\n") + query;
    if (!v.checkOption.isEmpty())
        sql += QStringLiteral("\nWITH %1 CHECK OPTION").arg(v.checkOption);
    return sql;
}

// CREATE MATERIALIZED VIEW with its column list, access method, tablespace, query and whether
// it is filled now.
QString createMaterializedView(const PgDialect &dialect, const ViewDef &v)
{
    QString sql = QStringLiteral("CREATE MATERIALIZED VIEW %1.%2")
                      .arg(dialect.quoteIdentifier(v.schema), dialect.quoteIdentifier(v.name));
    if (!v.columnNames.isEmpty())
        sql += QStringLiteral(" (%1)").arg(quoteList(dialect, v.columnNames));
    if (!v.accessMethod.trimmed().isEmpty())
        sql += QStringLiteral(" USING %1").arg(dialect.quoteIdentifier(v.accessMethod.trimmed()));
    if (!v.tablespace.trimmed().isEmpty())
        sql += QStringLiteral(" TABLESPACE %1")
                   .arg(dialect.quoteIdentifier(v.tablespace.trimmed()));
    QString query = v.query.trimmed();
    while (query.endsWith(u';'))
        query = query.chopped(1).trimmed();
    sql += QStringLiteral(" AS\n") + query;
    sql += v.withData ? QStringLiteral("\nWITH DATA") : QStringLiteral("\nWITH NO DATA");
    return sql;
}

// Indexes compare by what CREATE INDEX writes, not by the definition text the server gave.
bool sameIndex(const IndexDef &a, const IndexDef &b)
{
    return a.name == b.name && a.columns == b.columns && a.unique == b.unique
        && a.method.compare(b.method, Qt::CaseInsensitive) == 0
        && a.predicate.trimmed() == b.predicate.trimmed();
}

// A materialized view (decision 256): created with its indexes; a new query, column list or
// access method drops and creates it again (destructive: its rows are computed again and what
// was granted on it is lost); the tablespace is moved, indexes dropped and created by name,
// WITH [NO] DATA is a refresh, the comment set.
DdlPlan materializedViewChanges(const PgDialect &dialect, const ViewChange &change)
{
    const ViewDef &before = change.before;
    const ViewDef &after = change.after;
    const QString name
        = dialect.quoteIdentifier(after.schema) + u'.' + dialect.quoteIdentifier(after.name);
    TableDef columns; // index parts naming a column are quoted
    columns.columns = after.columns;
    const auto createIndex = [&](const IndexDef &index) {
        return step(createIndexSql(dialect, columns, index, name));
    };
    const auto comment = [&] {
        return step(QStringLiteral("COMMENT ON MATERIALIZED VIEW %1 IS %2")
                        .arg(name, commentText(dialect, after.comment)));
    };
    const auto created = [&](DdlPlan &plan) {
        plan.steps << step(createMaterializedView(dialect, after));
        for (const IndexDef &index : after.indexes)
            plan.steps << createIndex(index);
        if (!after.comment.isEmpty())
            plan.steps << comment();
    };
    DdlPlan plan;
    plan.transactional = true;
    if (change.creates()) {
        created(plan);
        return plan;
    }
    if (after.name != before.name)
        plan.steps << step(QStringLiteral("ALTER MATERIALIZED VIEW %1.%2 RENAME TO %3")
                               .arg(dialect.quoteIdentifier(before.schema),
                                    dialect.quoteIdentifier(before.name),
                                    dialect.quoteIdentifier(after.name)));
    if (change.recreate || after.query.trimmed() != before.query.trimmed()
        || after.columnNames != before.columnNames
        || after.accessMethod.trimmed() != before.accessMethod.trimmed()) {
        plan.steps << DdlStep{.sql = QStringLiteral("DROP MATERIALIZED VIEW %1").arg(name),
                              .destructive = true,
                              .note = QStringLiteral("Drops materialized view %1 and creates it "
                                                     "again: its rows are computed again and "
                                                     "what was granted on it is lost")
                                          .arg(after.name),
                              .failIfRows = false};
        created(plan);
        return plan;
    }
    if (after.tablespace.trimmed() != before.tablespace.trimmed())
        plan.steps << step(QStringLiteral("ALTER MATERIALIZED VIEW %1 SET TABLESPACE %2")
                               .arg(name,
                                    after.tablespace.trimmed().isEmpty()
                                        ? QStringLiteral("pg_default")
                                        : dialect.quoteIdentifier(after.tablespace.trimmed())));
    for (const IndexDef &was : before.indexes) {
        const auto now = std::ranges::find_if(
            after.indexes, [&](const IndexDef &i) { return i.name == was.name; });
        if (now == after.indexes.end() || !sameIndex(*now, was))
            plan.steps << step(
                QStringLiteral("DROP INDEX %1.%2")
                    .arg(dialect.quoteIdentifier(after.schema), dialect.quoteIdentifier(was.name)));
    }
    for (const IndexDef &index : after.indexes) {
        const auto was = std::ranges::find_if(
            before.indexes, [&](const IndexDef &i) { return i.name == index.name; });
        if (was == before.indexes.end() || !sameIndex(*was, index))
            plan.steps << createIndex(index);
    }
    if (after.withData != before.withData)
        plan.steps << step(
            QStringLiteral("REFRESH MATERIALIZED VIEW %1%2")
                .arg(name, after.withData ? QString() : QStringLiteral(" WITH NO DATA")));
    if (after.comment != before.comment)
        plan.steps << comment();
    return plan;
}

} // namespace

Result<DdlPlan> PgDialect::refreshMaterializedView(const ObjectPath &path, bool concurrently) const
{
    if (path.isRoot() || path.last().kind != kind::MaterializedView || path.last().name.isEmpty())
        return fail(DbError::Category::Other, QStringLiteral("Not a materialized view."));
    DdlPlan plan;
    plan.transactional = false;
    plan.steps << step(
        QStringLiteral("REFRESH MATERIALIZED VIEW %1%2")
            .arg(concurrently ? QStringLiteral("CONCURRENTLY ") : QString(), qualifiedName(path)));
    return plan;
}

Result<DdlPlan> PgDialect::viewChanges(const ViewChange &change) const
{
    if (Result<void> ok = checkViewChange(change); !ok)
        return fail(ok.error());
    const ViewDef &before = change.before;
    const ViewDef &after = change.after;
    if (after.kind == kind::MaterializedView)
        return materializedViewChanges(*this, change);
    const QString name = quoteIdentifier(after.schema) + u'.' + quoteIdentifier(after.name);
    const auto comment = [&] {
        return step(QStringLiteral("COMMENT ON VIEW %1 IS %2")
                        .arg(name, commentText(*this, after.comment)));
    };
    DdlPlan plan;
    plan.transactional = true;
    if (change.creates()) {
        plan.steps << step(createView(*this, after, false));
        if (!after.comment.isEmpty())
            plan.steps << comment();
        return plan;
    }
    if (after.name != before.name)
        plan.steps << step(QStringLiteral("ALTER VIEW %1.%2 RENAME TO %3")
                               .arg(quoteIdentifier(before.schema), quoteIdentifier(before.name),
                                    quoteIdentifier(after.name)));
    const bool defined = after.query.trimmed() != before.query.trimmed()
        || after.columnNames != before.columnNames || after.checkOption != before.checkOption
        || after.securityBarrier != before.securityBarrier
        || after.securityInvoker != before.securityInvoker;
    if (change.recreate) {
        plan.steps << DdlStep{.sql = QStringLiteral("DROP VIEW %1").arg(name),
                              .destructive = true,
                              .note = QStringLiteral("Drops view %1 and creates it again: what "
                                                     "was granted on it is lost")
                                          .arg(after.name),
                              .failIfRows = false};
        plan.steps << step(createView(*this, after, false));
        if (!after.comment.isEmpty())
            plan.steps << comment();
        return plan;
    }
    if (defined)
        plan.steps << step(createView(*this, after, true));
    if (after.comment != before.comment)
        plan.steps << comment();
    return plan;
}

namespace {

// Dollar quotes that don't occur in the body: $$, else $body$, $body1$…
QString dollarTag(const QString &body)
{
    if (!body.contains(u"$$"_s))
        return u"$$"_s;
    for (int i = 0;; ++i) {
        const QString tag = i == 0 ? u"$body$"_s : u"$body%1$"_s.arg(i);
        if (!body.contains(tag))
            return tag;
    }
}

// A SET value as proconfig keeps it ("owl, pg_temp"): list settings element by element, each
// a bare word or already quoted as written, else a literal; any other setting one literal.
QString settingValue(const PgDialect &dialect, const QString &name, const QString &value)
{
    static const QStringList lists{u"search_path"_s, u"temp_tablespaces"_s,
                                   u"local_preload_libraries"_s, u"session_preload_libraries"_s};
    const auto literal = [&](const QString &text) {
        return dialect.quoteLiteral(Value::text(text));
    };
    if (!lists.contains(name.toLower()))
        return literal(value);
    QStringList out;
    for (const QString &element : value.split(u',')) {
        const QString e = element.trimmed();
        const bool bare = !e.isEmpty() && std::ranges::all_of(e, [](QChar c) {
            return c.isLetterOrNumber() || c == u'_' || c == u'$';
        });
        const bool quoted = e.size() >= 2 && e.startsWith(u'"') && e.endsWith(u'"');
        out << (bare || quoted ? e : literal(e));
    }
    return out.join(u", "_s);
}

// schema.name(IN a integer, …): how ALTER, COMMENT and DROP name one overload.
QString routineSignature(const PgDialect &dialect, const RoutineDef &r)
{
    return dialect.quoteIdentifier(r.schema) + u'.' + dialect.quoteIdentifier(r.name)
        + routineArguments(dialect, r.arguments, false);
}

QString routineWord(const RoutineDef &r)
{
    return r.kind == kind::Function ? u"FUNCTION"_s : u"PROCEDURE"_s;
}

// CREATE [OR REPLACE] FUNCTION / PROCEDURE with its arguments, return type, language, options
// and body.
QString createRoutine(const PgDialect &dialect, const RoutineDef &r, bool orReplace)
{
    const bool function = r.kind == kind::Function;
    QString sql = u"CREATE %1%2 %3.%4%5"_s.arg(
        orReplace ? u"OR REPLACE "_s : QString(), routineWord(r), dialect.quoteIdentifier(r.schema),
        dialect.quoteIdentifier(r.name), routineArguments(dialect, r.arguments, true));
    if (function) {
        if (!r.returnsTable.isEmpty()) {
            QStringList columns;
            for (const RoutineArgument &c : r.returnsTable)
                columns << dialect.quoteIdentifier(c.name) + u' ' + c.type.trimmed();
            sql += u"\nRETURNS TABLE ("_s + columns.join(u", "_s) + u')';
        } else {
            sql += u"\nRETURNS "_s + r.returnType.trimmed();
        }
    }
    if (!r.language.isEmpty())
        sql += u"\nLANGUAGE "_s + r.language;
    QStringList options;
    if (function) {
        if (!r.volatility.isEmpty() && r.volatility != u"VOLATILE")
            options << r.volatility;
        if (r.strict)
            options << u"STRICT"_s;
        if (r.leakproof)
            options << u"LEAKPROOF"_s;
        if (!r.parallel.isEmpty() && r.parallel != u"UNSAFE")
            options << u"PARALLEL "_s + r.parallel;
    }
    if (r.securityDefiner)
        options << u"SECURITY DEFINER"_s;
    if (function && r.cost > 0)
        options << u"COST "_s + QString::number(r.cost);
    const bool set = !r.returnsTable.isEmpty()
        || r.returnType.trimmed().startsWith(u"SETOF "_s, Qt::CaseInsensitive);
    if (function && set && r.rows > 0)
        options << u"ROWS "_s + QString::number(r.rows);
    if (!options.isEmpty())
        sql += u'\n' + options.join(u' ');
    for (const QString &line : r.config) {
        const qsizetype eq = line.indexOf(u'=');
        if (eq > 0)
            sql += u"\nSET %1 = %2"_s.arg(
                line.left(eq).trimmed(),
                settingValue(dialect, line.left(eq).trimmed(), line.mid(eq + 1)));
    }
    if (r.standardBody) {
        sql += u'\n' + r.body.trimmed();
    } else {
        // On lines of its own: the catalog takes one line break off each end (routine()).
        const QString tag = dollarTag(r.body);
        sql += u"\nAS "_s + tag + u'\n' + r.body + u'\n' + tag;
    }
    return sql;
}

} // namespace

Result<DdlPlan> PgDialect::routineChanges(const RoutineChange &change) const
{
    if (Result<void> ok = checkRoutineChange(change); !ok)
        return fail(ok.error());
    const RoutineDef &before = change.before;
    const RoutineDef &after = change.after;
    static const QStringList volatilities{u"VOLATILE"_s, u"STABLE"_s, u"IMMUTABLE"_s};
    static const QStringList parallels{u"UNSAFE"_s, u"RESTRICTED"_s, u"SAFE"_s};
    if (!volatilities.contains(after.volatility))
        return fail(DbError::Category::Other,
                    u"Unknown volatility \"%1\"."_s.arg(after.volatility));
    if (!parallels.contains(after.parallel))
        return fail(DbError::Category::Other,
                    u"Unknown parallel safety \"%1\"."_s.arg(after.parallel));
    if (after.kind == kind::Procedure
        && std::ranges::any_of(after.arguments,
                               [](const RoutineArgument &a) { return a.mode == u"VARIADIC"; }))
        return fail(DbError::Category::Other, u"A procedure can't take VARIADIC arguments."_s);
    const auto comment = [&] {
        return step(u"COMMENT ON %1 %2 IS %3"_s.arg(
            routineWord(after), routineSignature(*this, after), commentText(*this, after.comment)));
    };
    DdlPlan plan;
    plan.transactional = true;
    const auto create = [&] {
        plan.steps << step(createRoutine(*this, after, false));
        if (!after.comment.isEmpty())
            plan.steps << comment();
    };
    if (change.creates()) {
        create();
        return plan;
    }
    // C and internal functions name an object file or a built-in, which this form doesn't
    // write: only their name and comment change.
    static const QStringList external{u"c"_s, u"internal"_s};
    const bool defined = after.body != before.body || after.standardBody != before.standardBody
        || after.language != before.language || after.volatility != before.volatility
        || after.strict != before.strict || after.securityDefiner != before.securityDefiner
        || after.leakproof != before.leakproof || after.parallel != before.parallel
        || after.cost != before.cost || after.rows != before.rows || after.config != before.config;
    const bool signature = after.arguments != before.arguments
        || after.returnType.trimmed() != before.returnType.trimmed()
        || after.returnsTable != before.returnsTable;
    if ((defined || signature) && external.contains(before.language.toLower()))
        return fail(DbError::Category::Unsupported,
                    u"Functions written in %1 can only be renamed and commented here."_s.arg(
                        before.language));
    if (signature) {
        const QString noun = after.kind == kind::Function ? u"function"_s : u"procedure"_s;
        plan.steps << DdlStep{
            .sql = u"DROP %1 %2"_s.arg(routineWord(before), routineSignature(*this, before)),
            .destructive = true,
            .note = u"Drops %1 %2 and creates it again with its new "
                    "arguments or return type: what was granted on it and "
                    "what depends on it are lost"_s.arg(noun, before.name),
            .failIfRows = false};
        create();
        return plan;
    }
    if (after.name != before.name) {
        plan.steps << step(u"ALTER %1 %2 RENAME TO %3"_s.arg(
            routineWord(before), routineSignature(*this, before), quoteIdentifier(after.name)));
    }
    if (defined)
        plan.steps << step(createRoutine(*this, after, true));
    if (after.comment != before.comment)
        plan.steps << comment();
    return plan;
}

namespace {

QString triggerTable(const PgDialect &dialect, const TriggerDef &t)
{
    return dialect.quoteIdentifier(t.schema) + u'.' + dialect.quoteIdentifier(t.table);
}

QString createTrigger(const PgDialect &dialect, const TriggerDef &t)
{
    QStringList events;
    for (const QString &event : t.events) {
        if (event == u"UPDATE" && !t.updateColumns.isEmpty())
            events << u"UPDATE OF "_s + quoteList(dialect, t.updateColumns);
        else
            events << event;
    }
    QString sql
        = u"CREATE TRIGGER %1 %2 %3 ON %4"_s.arg(dialect.quoteIdentifier(t.name), t.timing,
                                                 events.join(u" OR "_s), triggerTable(dialect, t));
    if (!t.oldTable.isEmpty() || !t.newTable.isEmpty()) {
        sql += u"\nREFERENCING"_s;
        if (!t.oldTable.isEmpty())
            sql += u" OLD TABLE AS "_s + dialect.quoteIdentifier(t.oldTable);
        if (!t.newTable.isEmpty())
            sql += u" NEW TABLE AS "_s + dialect.quoteIdentifier(t.newTable);
    }
    sql += t.forEachRow ? u"\nFOR EACH ROW"_s : u"\nFOR EACH STATEMENT"_s;
    if (!t.when.trimmed().isEmpty())
        sql += u"\nWHEN ("_s + t.when.trimmed() + u')';
    QStringList arguments;
    for (const QString &argument : t.functionArguments)
        arguments << dialect.quoteLiteral(Value::text(argument));
    sql += u"\nEXECUTE FUNCTION %1(%2)"_s.arg(t.function.trimmed(), arguments.join(u", "_s));
    return sql;
}

// ALTER TABLE … ENABLE [ALWAYS | REPLICA] / DISABLE TRIGGER.
QString enableTrigger(const PgDialect &dialect, const TriggerDef &t)
{
    const QString how = t.enabled == u"DISABLED" ? u"DISABLE"_s
        : t.enabled == u"ALWAYS"                 ? u"ENABLE ALWAYS"_s
        : t.enabled == u"REPLICA"                ? u"ENABLE REPLICA"_s
                                                 : u"ENABLE"_s;
    return u"ALTER TABLE %1 %2 TRIGGER %3"_s.arg(triggerTable(dialect, t), how,
                                                 dialect.quoteIdentifier(t.name));
}

} // namespace

Result<DdlPlan> PgDialect::triggerChanges(const TriggerChange &change) const
{
    if (Result<void> ok = checkTriggerChange(change, objectEditFeatures()); !ok)
        return fail(ok.error());
    const TriggerDef &before = change.before;
    const TriggerDef &after = change.after;
    const auto comment = [&] {
        return step(u"COMMENT ON TRIGGER %1 ON %2 IS %3"_s.arg(quoteIdentifier(after.name),
                                                               triggerTable(*this, after),
                                                               commentText(*this, after.comment)));
    };
    DdlPlan plan;
    plan.transactional = true;
    // Created enabled, without a comment: restated when they differ.
    const auto create = [&] {
        plan.steps << step(createTrigger(*this, after));
        if (after.enabled != u"ORIGIN")
            plan.steps << step(enableTrigger(*this, after));
        if (!after.comment.isEmpty())
            plan.steps << comment();
    };
    if (change.creates()) {
        if (after.constraint)
            return fail(DbError::Category::Unsupported,
                        u"Constraint triggers are created with SQL."_s);
        create();
        return plan;
    }
    const bool defined = after.table != before.table || after.timing != before.timing
        || after.events != before.events || after.updateColumns != before.updateColumns
        || after.forEachRow != before.forEachRow || after.when.trimmed() != before.when.trimmed()
        || after.function.trimmed() != before.function.trimmed()
        || after.functionArguments != before.functionArguments || after.oldTable != before.oldTable
        || after.newTable != before.newTable;
    if (defined) {
        if (before.constraint)
            return fail(DbError::Category::Unsupported,
                        u"Constraint triggers can only be renamed, enabled and commented here."_s);
        // In one transaction: nothing is lost (a trigger has no grants or dependents).
        plan.steps << step(u"DROP TRIGGER %1 ON %2"_s.arg(quoteIdentifier(before.name),
                                                          triggerTable(*this, before)));
        create();
        return plan;
    }
    if (after.name != before.name) {
        plan.steps << step(u"ALTER TRIGGER %1 ON %2 RENAME TO %3"_s.arg(
            quoteIdentifier(before.name), triggerTable(*this, before),
            quoteIdentifier(after.name)));
    }
    if (after.enabled != before.enabled)
        plan.steps << step(enableTrigger(*this, after));
    if (after.comment != before.comment)
        plan.steps << comment();
    return plan;
}

// A trigger is named on its table: DROP TRIGGER name ON schema.table.
Result<DdlPlan> PgDialect::sequenceChanges(const SequenceChange &change) const
{
    if (Result<void> ok = checkSequenceChange(change); !ok)
        return fail(ok.error());
    const SequenceDef &before = change.before;
    const SequenceDef &after = change.after;
    static const QStringList types{u"smallint"_s, u"integer"_s, u"bigint"_s};
    const QString type = after.dataType.trimmed().toLower();
    if (!type.isEmpty() && !types.contains(type))
        return fail(
            DbError::Category::Other,
            u"A sequence is a smallint, integer or bigint, not \"%1\"."_s.arg(after.dataType));
    const QString owner = after.ownedByTable.trimmed().isEmpty()
        ? u"NONE"_s
        : quoteIdentifier(after.schema) + u'.' + quoteIdentifier(after.ownedByTable.trimmed())
            + u'.' + quoteIdentifier(after.ownedByColumn.trimmed());
    const bool ownerChanged = after.ownedByTable.trimmed() != before.ownedByTable.trimmed()
        || after.ownedByColumn.trimmed() != before.ownedByColumn.trimmed();
    if (before.identity && ownerChanged)
        return fail(DbError::Category::Other,
                    u"The sequence of an identity column stays with its column."_s);
    QStringList options;
    // AS first: PostgreSQL then fits a minimum and maximum left at the old type's bounds.
    if (!type.isEmpty() && (change.creates() || type != before.dataType.trimmed().toLower()))
        options << u"AS "_s + type;
    options << sequenceOptions(change);
    if (change.creates() ? !after.ownedByTable.trimmed().isEmpty() : ownerChanged)
        options << u"OWNED BY "_s + owner;
    const QString name = quoteIdentifier(after.schema) + u'.' + quoteIdentifier(after.name);
    DdlPlan plan;
    plan.transactional = true;
    const auto statement = [](const QString &head, const QStringList &clauses) {
        return clauses.isEmpty() ? head : head + u'\n' + clauses.join(u'\n');
    };
    if (change.creates()) {
        plan.steps << step(statement(u"CREATE SEQUENCE "_s + name, options));
    } else {
        const QString old = quoteIdentifier(before.schema) + u'.' + quoteIdentifier(before.name);
        if (!options.isEmpty())
            plan.steps << step(statement(u"ALTER SEQUENCE "_s + old, options));
        if (after.name != before.name)
            plan.steps << step(
                u"ALTER SEQUENCE %1 RENAME TO %2"_s.arg(old, quoteIdentifier(after.name)));
    }
    if (change.creates() ? !after.comment.isEmpty() : after.comment != before.comment)
        plan.steps << step(
            u"COMMENT ON SEQUENCE %1 IS %2"_s.arg(name, commentText(*this, after.comment)));
    return plan;
}

namespace {

// A collation as COLLATE takes it: quoted ("en_US.utf8"), unless typed with quotes (a qualified
// one: "public"."mine").
QString collationName(const PgDialect &dialect, const QString &collation)
{
    const QString c = collation.trimmed();
    return c.contains(u'"') ? c : dialect.quoteIdentifier(c);
}

// "type [COLLATE c]": a composite type's attribute's type.
QString attributeType(const PgDialect &dialect, const TypeMember &m)
{
    QString out = m.type.trimmed();
    if (!m.collation.trimmed().isEmpty())
        out += u" COLLATE "_s + collationName(dialect, m.collation);
    return out;
}

// "name type [COLLATE c]": an attribute as CREATE TYPE and ADD ATTRIBUTE take it.
QString attributeText(const PgDialect &dialect, const TypeMember &m)
{
    return dialect.quoteIdentifier(m.name) + u' ' + attributeType(dialect, m);
}

// "[CONSTRAINT name] CHECK (expression)": a domain's check.
QString checkText(const PgDialect &dialect, const TypeMember &m)
{
    QString out;
    if (!m.name.isEmpty())
        out = u"CONSTRAINT "_s + dialect.quoteIdentifier(m.name) + u' ';
    return out + u"CHECK ("_s + m.expression.trimmed() + u')';
}

// CREATE TYPE / CREATE DOMAIN for a type as `t` has it, named `name`.
QString createType(const PgDialect &dialect, const TypeDef &t, const QString &name)
{
    if (t.variety == u"enum") {
        QStringList labels;
        for (const TypeMember &m : t.values)
            labels << dialect.quoteLiteral(Value::text(m.name));
        return u"CREATE TYPE %1 AS ENUM (%2)"_s.arg(name, labels.join(u", "_s));
    }
    if (t.variety == u"domain") {
        QString sql = u"CREATE DOMAIN %1 AS %2"_s.arg(name, t.baseType.trimmed());
        if (!t.collation.trimmed().isEmpty())
            sql += u" COLLATE "_s + collationName(dialect, t.collation);
        if (!t.defaultValue.trimmed().isEmpty())
            sql += u" DEFAULT "_s + t.defaultValue.trimmed();
        if (t.notNull)
            sql += u" NOT NULL"_s;
        for (const TypeMember &m : t.checks)
            sql += u"\n    "_s + checkText(dialect, m);
        return sql;
    }
    if (t.variety == u"composite") {
        QStringList attributes;
        for (const TypeMember &m : t.attributes)
            attributes << u"    "_s + attributeText(dialect, m);
        return attributes.isEmpty()
            ? u"CREATE TYPE %1 AS ()"_s.arg(name)
            : u"CREATE TYPE %1 AS (\n%2\n)"_s.arg(name, attributes.join(u",\n"_s));
    }
    QStringList options{u"SUBTYPE = "_s + t.subtype.trimmed()};
    if (!t.subtypeOpClass.trimmed().isEmpty())
        options << u"SUBTYPE_OPCLASS = "_s + t.subtypeOpClass.trimmed();
    if (!t.collation.trimmed().isEmpty())
        options << u"COLLATION = "_s + collationName(dialect, t.collation);
    if (!t.canonical.trimmed().isEmpty())
        options << u"CANONICAL = "_s + t.canonical.trimmed();
    if (!t.subtypeDiff.trimmed().isEmpty())
        options << u"SUBTYPE_DIFF = "_s + t.subtypeDiff.trimmed();
    return u"CREATE TYPE %1 AS RANGE (%2)"_s.arg(name, options.join(u", "_s));
}

const TypeMember *memberNamed(const QList<TypeMember> &members, const QString &name)
{
    const auto it = std::ranges::find(members, name, &TypeMember::name);
    return it == members.end() ? nullptr : &*it;
}

bool sameType(const QString &a, const QString &b)
{
    return a.trimmed().compare(b.trimmed(), Qt::CaseInsensitive) == 0;
}

} // namespace

Result<DdlPlan> PgDialect::typeChanges(const TypeChange &change) const
{
    if (Result<void> ok = checkTypeChange(change); !ok)
        return fail(ok.error());
    const TypeDef &before = change.before;
    const TypeDef &after = change.after;
    const bool domain = after.variety == u"domain";
    const QString word = domain ? u"DOMAIN"_s : u"TYPE"_s;
    const QString name = quoteIdentifier(after.schema) + u'.' + quoteIdentifier(after.name);
    const auto label = [this](const QString &text) {
        return quoteLiteral(Value::text(text));
    };
    DdlPlan plan;
    plan.transactional = true;
    bool commented = false; // a created type's comment
    if (change.creates()) {
        plan.steps << step(createType(*this, after, name));
        commented = !after.comment.isEmpty();
    } else {
        const QString old = quoteIdentifier(before.schema) + u'.' + quoteIdentifier(before.name);
        const auto alter = [&](const QString &rest) {
            plan.steps << step(u"ALTER %1 %2 %3"_s.arg(word, old, rest));
        };
        bool renamed = false; // by a drop and create under the new name
        if (after.variety == u"enum") {
            // Renamed values first: the new ones are placed by their neighbors' new labels.
            for (const TypeMember &m : after.values) {
                if (!m.origin.isEmpty() && m.origin != m.name)
                    alter(u"RENAME VALUE %1 TO %2"_s.arg(label(m.origin), label(m.name)));
            }
            for (qsizetype i = 0; i < after.values.size(); ++i) {
                const TypeMember &m = after.values.at(i);
                if (!m.origin.isEmpty())
                    continue;
                QString sql = u"ADD VALUE "_s + label(m.name);
                if (i > 0)
                    sql += u" AFTER "_s + label(after.values.at(i - 1).name);
                else if (after.values.size() > 1)
                    sql += u" BEFORE "_s + label(after.values.at(1).name);
                alter(sql);
            }
        } else if (domain) {
            if (!sameType(after.baseType, before.baseType))
                return fail(DbError::Category::Other,
                            u"A domain's base type can't change: create another domain."_s);
            if (after.collation.trimmed() != before.collation.trimmed())
                return fail(DbError::Category::Other,
                            u"A domain's collation can't change: create another domain."_s);
            if (after.defaultValue.trimmed() != before.defaultValue.trimmed())
                alter(after.defaultValue.trimmed().isEmpty()
                          ? u"DROP DEFAULT"_s
                          : u"SET DEFAULT "_s + after.defaultValue.trimmed());
            if (after.notNull != before.notNull)
                alter(after.notNull ? u"SET NOT NULL"_s : u"DROP NOT NULL"_s);
            // Checks gone or with another expression are dropped (and added again); one only
            // renamed is renamed.
            QStringList kept;
            for (const TypeMember &m : after.checks) {
                const TypeMember *was
                    = m.origin.isEmpty() ? nullptr : memberNamed(before.checks, m.origin);
                if (was && was->expression.trimmed() == m.expression.trimmed())
                    kept << m.origin;
            }
            for (const TypeMember &m : before.checks) {
                if (!kept.contains(m.name))
                    alter(u"DROP CONSTRAINT "_s + quoteIdentifier(m.name));
            }
            for (const TypeMember &m : after.checks) {
                if (kept.contains(m.origin) && m.origin != m.name && !m.name.isEmpty())
                    alter(u"RENAME CONSTRAINT %1 TO %2"_s.arg(quoteIdentifier(m.origin),
                                                              quoteIdentifier(m.name)));
            }
            for (const TypeMember &m : after.checks) {
                if (!kept.contains(m.origin) || m.origin.isEmpty())
                    alter(u"ADD "_s + checkText(*this, m));
            }
        } else if (after.variety == u"composite") {
            QStringList kept;
            for (const TypeMember &m : after.attributes) {
                if (!m.origin.isEmpty())
                    kept << m.origin;
            }
            for (const TypeMember &m : before.attributes) {
                if (kept.contains(m.name))
                    continue;
                DdlStep drop
                    = step(u"ALTER TYPE %1 DROP ATTRIBUTE %2"_s.arg(old, quoteIdentifier(m.name)));
                drop.destructive = true;
                drop.note = u"Drops attribute %1 of type %2: its values in columns of the type "
                            "are lost"_s.arg(m.name, before.name);
                plan.steps << drop;
            }
            for (const TypeMember &m : after.attributes) {
                if (!m.origin.isEmpty() && m.origin != m.name)
                    alter(u"RENAME ATTRIBUTE %1 TO %2"_s.arg(quoteIdentifier(m.origin),
                                                             quoteIdentifier(m.name)));
            }
            for (const TypeMember &m : after.attributes) {
                const TypeMember *was
                    = m.origin.isEmpty() ? nullptr : memberNamed(before.attributes, m.origin);
                if (!was)
                    alter(u"ADD ATTRIBUTE "_s + attributeText(*this, m));
                else if (!sameType(m.type, was->type)
                         || m.collation.trimmed() != was->collation.trimmed())
                    alter(u"ALTER ATTRIBUTE %1 SET DATA TYPE %2"_s.arg(quoteIdentifier(m.name),
                                                                       attributeType(*this, m)));
            }
        } else if (!sameType(after.subtype, before.subtype)
                   || after.subtypeOpClass.trimmed() != before.subtypeOpClass.trimmed()
                   || after.collation.trimmed() != before.collation.trimmed()
                   || after.canonical.trimmed() != before.canonical.trimmed()
                   || after.subtypeDiff.trimmed() != before.subtypeDiff.trimmed()) {
            // A range can't be altered: dropped and created again, under its new name.
            DdlStep drop = step(u"DROP TYPE "_s + old);
            drop.destructive = true;
            drop.note = u"Drops range type %1 and creates it again: what was granted on it is "
                        "lost"_s.arg(before.name);
            plan.steps << drop << step(createType(*this, after, name));
            renamed = true;
            commented = !after.comment.isEmpty();
        }
        if (after.name != before.name && !renamed)
            alter(u"RENAME TO "_s + quoteIdentifier(after.name));
        commented = commented || after.comment != before.comment;
    }
    if (commented)
        plan.steps << step(
            u"COMMENT ON %1 %2 IS %3"_s.arg(word, name, commentText(*this, after.comment)));
    return plan;
}

Result<DdlPlan> PgDialect::extensionChanges(const ExtensionChange &change) const
{
    if (Result<void> ok = checkExtensionChange(change); !ok)
        return fail(ok.error());
    const ExtensionDef &before = change.before;
    const ExtensionDef &after = change.after;
    const QString name = quoteIdentifier(after.name);
    DdlPlan plan;
    plan.transactional = true;
    bool commented = false;
    if (change.creates()) {
        QString sql = u"CREATE EXTENSION "_s + name;
        if (!after.schema.trimmed().isEmpty())
            sql += u" SCHEMA "_s + quoteIdentifier(after.schema.trimmed());
        if (!after.version.trimmed().isEmpty())
            sql += u" VERSION "_s + quoteLiteral(Value::text(after.version.trimmed()));
        if (after.cascade)
            sql += u" CASCADE"_s;
        plan.steps << step(sql);
        commented = !after.comment.isEmpty();
    } else {
        // The update first: the new version's scripts run where the objects are now.
        if (after.version != before.version)
            plan.steps << step(u"ALTER EXTENSION %1 UPDATE TO %2"_s.arg(
                name, quoteLiteral(Value::text(after.version))));
        if (after.schema != before.schema)
            plan.steps << step(
                u"ALTER EXTENSION %1 SET SCHEMA %2"_s.arg(name, quoteIdentifier(after.schema)));
        commented = after.comment != before.comment;
    }
    if (commented)
        plan.steps << step(
            u"COMMENT ON EXTENSION %1 IS %2"_s.arg(name, commentText(*this, after.comment)));
    return plan;
}

namespace {

// SASLprep (RFC 4013) as PostgreSQL's pg_saslprep() applies it to a SCRAM password; "" when
// the password is better taken as typed.
QString saslPrep(const QString &password)
{
    if (std::ranges::all_of(password, [](QChar c) { return c.unicode() < 0x80; }))
        return password;
    // Non-ASCII spaces (RFC 3454 C.1.2) become spaces; "commonly mapped to nothing" (B.1) go.
    const auto isSpace = [](char32_t c) {
        return c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200B) || c == 0x202F
            || c == 0x205F || c == 0x3000;
    };
    const auto isIgnorable = [](char32_t c) {
        return c == 0xAD || c == 0x34F || c == 0x1806 || (c >= 0x180B && c <= 0x180D)
            || (c >= 0x200B && c <= 0x200D) || c == 0x2060 || (c >= 0xFE00 && c <= 0xFE0F)
            || c == 0xFEFF;
    };
    QString mapped;
    for (const uint u : password.toUcs4()) {
        const auto c = static_cast<char32_t>(u);
        if (isSpace(c))
            mapped += u' ';
        else if (!isIgnorable(c))
            mapped += QString::fromUcs4(&c, 1);
    }
    QString normalized = mapped.normalized(QString::NormalizationForm_KC);
    // Prohibited output (C.2 to C.9, unassigned code points), or mixed directions: the server
    // then takes the password as typed.
    bool rtl = false;
    bool ltr = false;
    const QList<uint> chars = normalized.toUcs4();
    for (const uint u : chars) {
        const auto c = static_cast<char32_t>(u);
        const QChar::Category category = QChar::category(c);
        if (category == QChar::Other_Control || category == QChar::Other_PrivateUse
            || category == QChar::Other_Surrogate || category == QChar::Other_NotAssigned
            || QChar::isNonCharacter(c) || (c >= 0xFFF9 && c <= 0xFFFD)
            || (c >= 0x2FF0 && c <= 0x2FFB) || (c >= 0x200E && c <= 0x200F)
            || (c >= 0x202A && c <= 0x202E) || (c >= 0x206A && c <= 0x206F) || c == 0x340
            || c == 0x341 || c == 0xE0001 || (c >= 0xE0020 && c <= 0xE007F))
            return {};
        const QChar::Direction direction = QChar::direction(c);
        rtl = rtl || direction == QChar::DirR || direction == QChar::DirAL;
        ltr = ltr || direction == QChar::DirL;
    }
    if (rtl) {
        const auto isRtl = [](char32_t c) {
            const QChar::Direction d = QChar::direction(c);
            return d == QChar::DirR || d == QChar::DirAL;
        };
        if (ltr || !isRtl(chars.first()) || !isRtl(chars.last()))
            return {};
    }
    return normalized;
}

} // namespace

QString scramSha256Verifier(const QString &password, QByteArray salt, int iterations)
{
    if (salt.isEmpty()) {
        salt.resize(16);
        QRandomGenerator::system()->generate(salt.begin(), salt.end());
    }
    const QString prepared = saslPrep(password);
    const QByteArray key = (prepared.isEmpty() ? password : prepared).toUtf8();
    // PBKDF2-HMAC-SHA-256 with one block: U1 = HMAC(key, salt + INT(1)), Ui = HMAC(key, Ui-1),
    // the salted password their XOR.
    QMessageAuthenticationCode mac(QCryptographicHash::Sha256, key);
    mac.addData(salt);
    mac.addData(QByteArrayView("\0\0\0\1", 4));
    QByteArray u = mac.result();
    QByteArray salted = u;
    for (int i = 1; i < iterations; ++i) {
        mac.reset();
        mac.addData(u);
        u = mac.result();
        for (qsizetype b = 0; b < salted.size(); ++b)
            salted[b] = static_cast<char>(salted.at(b) ^ u.at(b));
    }
    const auto hmac = [&salted](QByteArrayView text) {
        return QMessageAuthenticationCode::hash(text, salted, QCryptographicHash::Sha256);
    };
    const QByteArray storedKey
        = QCryptographicHash::hash(hmac("Client Key"), QCryptographicHash::Sha256);
    const QByteArray serverKey = hmac("Server Key");
    return u"SCRAM-SHA-256$%1:%2$%3:%4"_s.arg(
        QString::number(iterations), QString::fromLatin1(salt.toBase64()),
        QString::fromLatin1(storedKey.toBase64()), QString::fromLatin1(serverKey.toBase64()));
}

namespace {

// What each kind of object takes, in GRANT's order (decision 268); MAINTAIN from PostgreSQL 17.
QStringList privilegesOf(const QString &of)
{
    if (of == kind::Database)
        return {u"CREATE"_s, u"CONNECT"_s, u"TEMPORARY"_s};
    if (of == kind::Schema)
        return {u"USAGE"_s, u"CREATE"_s};
    if (of == kind::Table || of == kind::View || of == kind::MaterializedView)
        return {u"SELECT"_s,   u"INSERT"_s,     u"UPDATE"_s,  u"DELETE"_s,
                u"TRUNCATE"_s, u"REFERENCES"_s, u"TRIGGER"_s, u"MAINTAIN"_s};
    if (of == kind::Sequence)
        return {u"USAGE"_s, u"SELECT"_s, u"UPDATE"_s};
    if (of == kind::Function || of == kind::Procedure)
        return {u"EXECUTE"_s};
    return {};
}

// What each kind of default privilege takes (ALTER DEFAULT PRIVILEGES names it in upper case).
QStringList defaultPrivilegesOf(const QString &objects)
{
    if (objects == u"tables")
        return privilegesOf(kind::Table);
    if (objects == u"sequences")
        return privilegesOf(kind::Sequence);
    if (objects == u"functions")
        return {u"EXECUTE"_s};
    if (objects == u"types")
        return {u"USAGE"_s};
    if (objects == u"schemas")
        return privilegesOf(kind::Schema);
    return {};
}

// A privilege list in GRANT's order.
QString privilegeList(QStringList privileges, const QStringList &order)
{
    std::ranges::sort(privileges, {}, [&order](const QString &p) { return order.indexOf(p); });
    return privileges.join(u", "_s);
}

// The revokes and grants that turn `was` into `now`, per key (an object, or a default
// privilege's owner, schema and objects): taken away, the grant option taken away, granted,
// granted with the grant option. `on` names the target (ON …), `revoke` / `grant` build the
// statement from the privileges.
struct PrivilegeSteps
{
    QList<DdlStep> revokes;
    QList<DdlStep> grants;
};

template<typename Key, typename Item>
void comparePrivileges(const QList<Item> &was, const QList<Item> &now, auto keyOf,
                       const auto &orderOf, const auto &revoke, const auto &grant,
                       PrivilegeSteps &out)
{
    QList<Key> keys;
    for (const Item &i : was) {
        if (!keys.contains(keyOf(i)))
            keys << keyOf(i);
    }
    for (const Item &i : now) {
        if (!keys.contains(keyOf(i)))
            keys << keyOf(i);
    }
    const auto find = [&keyOf](const QList<Item> &list, const Key &key,
                               const QString &privilege) -> const Item * {
        const auto it = std::ranges::find_if(
            list, [&](const Item &i) { return keyOf(i) == key && i.privilege == privilege; });
        return it == list.end() ? nullptr : &*it;
    };
    for (const Key &key : std::as_const(keys)) {
        QStringList taken;
        QStringList optionTaken;
        QStringList given;
        QStringList givenWithOption;
        QStringList privileges;
        for (const Item &i : was) {
            if (keyOf(i) == key && !privileges.contains(i.privilege))
                privileges << i.privilege;
        }
        for (const Item &i : now) {
            if (keyOf(i) == key && !privileges.contains(i.privilege))
                privileges << i.privilege;
        }
        for (const QString &privilege : std::as_const(privileges)) {
            const Item *before = find(was, key, privilege);
            const Item *after = find(now, key, privilege);
            if (before && !after)
                taken << privilege;
            else if (before && after && before->grantOption && !after->grantOption)
                optionTaken << privilege;
            else if (after && after->grantOption && (!before || !before->grantOption))
                givenWithOption << privilege;
            else if (after && !before)
                given << privilege;
        }
        const QStringList order = orderOf(key);
        if (!taken.isEmpty())
            out.revokes << revoke(key, privilegeList(taken, order), false);
        if (!optionTaken.isEmpty())
            out.revokes << revoke(key, privilegeList(optionTaken, order), true);
        if (!given.isEmpty())
            out.grants << grant(key, privilegeList(given, order), false);
        if (!givenWithOption.isEmpty())
            out.grants << grant(key, privilegeList(givenWithOption, order), true);
    }
}

using DefaultKey = std::tuple<QString, QString, QString>; // owner, schema, objects

} // namespace

// GRANT's name for an object: DATABASE d, SCHEMA s, TABLE s.t, SEQUENCE s.q, FUNCTION s.f(args).
QString PgDialect::privilegeTarget(const PrivilegeObject &object) const
{
    const QString name = quoteIdentifier(object.name);
    if (object.kind == kind::Database)
        return u"DATABASE "_s + name;
    if (object.kind == kind::Schema)
        return u"SCHEMA "_s + name;
    const QString qualified = quoteIdentifier(object.schema) + u'.' + name;
    if (object.kind == kind::Sequence)
        return u"SEQUENCE "_s + qualified;
    if (object.kind == kind::Function)
        return u"FUNCTION %1(%2)"_s.arg(qualified, object.arguments);
    if (object.kind == kind::Procedure)
        return u"PROCEDURE %1(%2)"_s.arg(qualified, object.arguments);
    return u"TABLE "_s + qualified;
}

Result<void> PgDialect::checkPrivileges(const RoleDef &role) const
{
    for (const PrivilegeGrant &g : role.privileges) {
        const PrivilegeObject &o = g.object;
        const bool inSchema = o.kind != kind::Database && o.kind != kind::Schema;
        if (o.name.isEmpty() || (inSchema && o.schema.isEmpty()))
            return fail(DbError::Category::Other, u"A privilege needs its object."_s);
        if (!privilegesOf(o.kind).contains(g.privilege))
            return fail(DbError::Category::Other,
                        u"%1 can't be granted on a %2."_s.arg(g.privilege, o.kind));
    }
    for (const DefaultPrivilege &d : role.defaultPrivileges) {
        if (d.owner.isEmpty())
            return fail(DbError::Category::Other,
                        u"A default privilege needs the role whose objects it is for."_s);
        if (d.owner == role.name)
            return fail(
                DbError::Category::Other,
                u"%1 owns what it creates: its own default privileges aren't set here."_s.arg(
                    role.name));
        if (!defaultPrivilegesOf(d.objects).contains(d.privilege))
            return fail(DbError::Category::Other,
                        u"%1 isn't a default privilege on %2."_s.arg(d.privilege, d.objects));
        if (d.objects == u"schemas" && !d.schema.isEmpty())
            return fail(DbError::Category::Other,
                        u"Default privileges on schemas are for every schema."_s);
    }
    return {};
}

void PgDialect::privilegeChanges(const RoleChange &change, QList<DdlStep> &steps) const
{
    const QList<PrivilegeGrant> none;
    const QList<DefaultPrivilege> noDefaults;
    const QList<PrivilegeGrant> &was = change.creates() ? none : change.before.privileges;
    const QList<DefaultPrivilege> &wasDefault
        = change.creates() ? noDefaults : change.before.defaultPrivileges;
    const QString role = quoteIdentifier(change.after.name);
    PrivilegeSteps out;
    comparePrivileges<PrivilegeObject>(
        was, change.after.privileges, [](const PrivilegeGrant &g) { return g.object; },
        [](const PrivilegeObject &o) { return privilegesOf(o.kind); },
        [&](const PrivilegeObject &o, const QString &list, bool option) {
            return step(u"REVOKE %1%2 ON %3 FROM %4"_s.arg(
                option ? u"GRANT OPTION FOR "_s : QString(), list, privilegeTarget(o), role));
        },
        [&](const PrivilegeObject &o, const QString &list, bool option) {
            return step(u"GRANT %1 ON %2 TO %3%4"_s.arg(
                list, privilegeTarget(o), role, option ? u" WITH GRANT OPTION"_s : QString()));
        },
        out);
    const auto alter = [this](const DefaultKey &key) {
        const auto &[owner, schema, objects] = key;
        return u"ALTER DEFAULT PRIVILEGES FOR ROLE %1%2 "_s.arg(
            quoteIdentifier(owner),
            schema.isEmpty() ? QString() : u" IN SCHEMA "_s + quoteIdentifier(schema));
    };
    comparePrivileges<DefaultKey>(
        wasDefault, change.after.defaultPrivileges,
        [](const DefaultPrivilege &d) { return DefaultKey{d.owner, d.schema, d.objects}; },
        [](const DefaultKey &key) { return defaultPrivilegesOf(std::get<2>(key)); },
        [&](const DefaultKey &key, const QString &list, bool option) {
            return step(
                alter(key)
                + u"REVOKE %1%2 ON %3 FROM %4"_s.arg(option ? u"GRANT OPTION FOR "_s : QString(),
                                                     list, std::get<2>(key).toUpper(), role));
        },
        [&](const DefaultKey &key, const QString &list, bool option) {
            return step(
                alter(key)
                + u"GRANT %1 ON %2 TO %3%4"_s.arg(list, std::get<2>(key).toUpper(), role,
                                                  option ? u" WITH GRANT OPTION"_s : QString()));
        },
        out);
    steps << out.revokes << out.grants;
}

Result<DdlPlan> PgDialect::roleChanges(const RoleChange &change) const
{
    if (Result<void> ok = checkRoleChange(change); !ok)
        return fail(ok.error());
    if (Result<void> ok = checkPrivileges(change.after); !ok)
        return fail(ok.error());
    const RoleDef &after = change.after;
    // What a new role has without saying (CREATE ROLE's defaults).
    const RoleDef before = change.creates() ? RoleDef{} : change.before;
    const QString name = quoteIdentifier(after.name);
    DdlPlan plan;
    plan.transactional = true;
    if (!change.creates() && after.name != before.name)
        plan.steps << step(u"ALTER ROLE %1 RENAME TO %2"_s.arg(quoteIdentifier(before.name), name));

    // The attributes that differ from `before`, each a keyword or its NO form.
    QStringList options;
    const auto flag = [&options](bool now, bool was, const QString &keyword) {
        if (now != was)
            options << (now ? keyword : u"NO"_s + keyword);
    };
    flag(after.canLogin, before.canLogin, u"LOGIN"_s);
    flag(after.superuser, before.superuser, u"SUPERUSER"_s);
    flag(after.createDb, before.createDb, u"CREATEDB"_s);
    flag(after.createRole, before.createRole, u"CREATEROLE"_s);
    flag(after.inherit, before.inherit, u"INHERIT"_s);
    flag(after.replication, before.replication, u"REPLICATION"_s);
    flag(after.bypassRls, before.bypassRls, u"BYPASSRLS"_s);
    if (after.connectionLimit != before.connectionLimit)
        options << u"CONNECTION LIMIT %1"_s.arg(after.connectionLimit);
    const QString validUntil = after.validUntil.trimmed();
    if (validUntil != before.validUntil.trimmed())
        options << u"VALID UNTIL "_s
                + quoteLiteral(Value::text(validUntil.isEmpty() ? u"infinity"_s : validUntil));
    QStringList shown = options;
    if (!after.password.isEmpty()) {
        options << u"PASSWORD "_s + quoteLiteral(Value::text(scramSha256Verifier(after.password)));
        shown << u"PASSWORD '%1'"_s.arg(maskedPassword);
    }
    const QString head = change.creates() ? u"CREATE ROLE "_s + name : u"ALTER ROLE "_s + name;
    if (change.creates() || !options.isEmpty()) {
        DdlStep role = step(options.isEmpty() ? head : head + u" WITH "_s + options.join(u' '));
        if (!after.password.isEmpty())
            role.display = head + u" WITH "_s + shown.join(u' ');
        plan.steps << role;
    }
    if (after.comment != before.comment)
        plan.steps << step(
            u"COMMENT ON ROLE %1 IS %2"_s.arg(name, commentText(*this, after.comment)));

    // Memberships: what goes first, then what comes. Of `granted` (a role) to `member`.
    QList<DdlStep> revokes;
    QList<DdlStep> grants;
    const auto membership
        = [&](const QString &granted, const QString &member,
              const std::optional<RoleMembership> &was, const std::optional<RoleMembership> &now) {
              const QString what = quoteIdentifier(granted);
              const QString who = quoteIdentifier(member);
              if (was && !now)
                  revokes << step(u"REVOKE %1 FROM %2"_s.arg(what, who));
              else if (was && now && was->admin && !now->admin)
                  revokes << step(u"REVOKE ADMIN OPTION FOR %1 FROM %2"_s.arg(what, who));
              else if (now && (!was || (now->admin && !was->admin)))
                  grants << step(u"GRANT %1 TO %2%3"_s.arg(
                      what, who, now->admin ? u" WITH ADMIN OPTION"_s : QString()));
          };
    const auto find = [](const QList<RoleMembership> &list,
                         const QString &role) -> std::optional<RoleMembership> {
        const auto it = std::ranges::find(list, role, &RoleMembership::role);
        return it == list.end() ? std::nullopt : std::optional<RoleMembership>(*it);
    };
    const auto compare
        = [&](const QList<RoleMembership> &was, const QList<RoleMembership> &now, bool memberOf) {
              QStringList roles;
              for (const RoleMembership &m : was)
                  roles << m.role;
              for (const RoleMembership &m : now) {
                  if (!roles.contains(m.role))
                      roles << m.role;
              }
              for (const QString &role : std::as_const(roles)) {
                  if (memberOf)
                      membership(role, after.name, find(was, role), find(now, role));
                  else
                      membership(after.name, role, find(was, role), find(now, role));
              }
          };
    compare(before.memberOf, after.memberOf, true);
    compare(before.members, after.members, false);
    plan.steps << revokes << grants;
    privilegeChanges(change, plan.steps);
    return plan;
}

Result<DdlPlan> PgDialect::dropRole(const RoleDef &def, bool /*user*/,
                                    const AccountFeatures & /*features*/, const QString &reassignTo,
                                    bool dropOwned) const
{
    const QString &name = def.name;
    if (name.trimmed().isEmpty())
        return fail(DbError::Category::Other, u"Nothing to drop."_s);
    if (reassignTo == name)
        return fail(DbError::Category::Other,
                    u"Give the objects of %1 to another role."_s.arg(name));
    const QString role = quoteIdentifier(name);
    DdlPlan plan;
    plan.transactional = true;
    if (!reassignTo.isEmpty())
        plan.steps << DdlStep{
            .sql = u"REASSIGN OWNED BY %1 TO %2"_s.arg(role, quoteIdentifier(reassignTo)),
            .destructive = true,
            .note = u"Gives what %1 owns in this database to %2"_s.arg(name, reassignTo),
            .failIfRows = false,
            .display = {}};
    if (dropOwned)
        plan.steps << DdlStep{
            .sql = u"DROP OWNED BY %1"_s.arg(role),
            .destructive = true,
            .note = u"Drops what %1 owns in this database and revokes its privileges"_s.arg(name),
            .failIfRows = false,
            .display = {}};
    plan.steps << DdlStep{.sql = u"DROP ROLE %1"_s.arg(role),
                          .destructive = true,
                          .note = u"Drops role %1"_s.arg(name),
                          .failIfRows = false,
                          .display = {}};
    return plan;
}

Result<DdlPlan> PgDialect::dropObject(const ObjectPath &path, bool cascade) const
{
    if (path.isRoot() || path.last().kind != kind::Trigger)
        return SqlDialect::dropObject(path, cascade);
    const QString table = path.find(kind::Table);
    if (path.last().name.isEmpty() || table.isEmpty())
        return fail(DbError::Category::Other, u"Nothing to drop."_s);
    DdlStep drop{.sql = u"DROP TRIGGER %1 ON %2.%3"_s.arg(quoteIdentifier(path.last().name),
                                                          quoteIdentifier(path.find(kind::Schema)),
                                                          quoteIdentifier(table)),
                 .destructive = true,
                 .note = u"Drops trigger %1"_s.arg(path.last().name),
                 .failIfRows = false};
    if (cascade)
        drop.sql += u" CASCADE"_s;
    DdlPlan plan;
    plan.steps << drop;
    return plan;
}

bool PgDialect::needsQuoting(QStringView name) const
{
    return SqlDialect::needsQuoting(name)
        || std::ranges::any_of(name, [](QChar c) { return c.isUpper(); });
}

QStringList PgDialect::completionKeywords(QStringView where) const
{
    namespace c = completion;
    if (where == c::Start)
        return {u"SHOW"_s,
                u"SET"_s,
                u"VACUUM"_s,
                u"ANALYZE"_s,
                u"COPY"_s,
                u"CREATE SCHEMA"_s,
                u"CREATE MATERIALIZED VIEW"_s,
                u"REFRESH MATERIALIZED VIEW"_s,
                u"TRUNCATE"_s};
    if (where == c::From)
        return {u"FULL JOIN"_s, u"OFFSET"_s};
    if (where == c::Condition)
        return {u"ILIKE"_s, u"NOT ILIKE"_s, u"SIMILAR TO"_s, u"IS DISTINCT FROM"_s};
    if (where == c::OrderBy)
        return {u"NULLS FIRST"_s, u"NULLS LAST"_s, u"OFFSET"_s};
    if (where == c::Set || where == c::Delete)
        return {u"RETURNING"_s};
    if (where == c::Values)
        return {u"ON CONFLICT"_s, u"RETURNING"_s};
    return {};
}

QList<CompletionFunction> PgDialect::completionFunctions() const
{
    static const QList<CompletionFunction> functions
        = loadCompletionFunctions(u":/owlsql/drivers/postgres/functions.json"_s);
    return functions;
}

QString PgDialect::findTextCondition(QStringView column, ValueKind kind, const QString &text,
                                     TextMatch match, bool matchCase) const
{
    // Text columns keep their type (an index on them still applies to an exact match).
    QString c = quoteIdentifier(column);
    if (kind != ValueKind::Text)
        c += u"::text"_s;
    if (match == TextMatch::Exact) {
        const QString literal = quoteLiteral(Value::text(text));
        return matchCase ? u"%1 = %2"_s.arg(c, literal)
                         : u"lower(%1) = lower(%2)"_s.arg(c, literal);
    }
    const QString pattern
        = (match == TextMatch::Contains ? u"%"_s : QString()) + escapeLike(text) + u"%"_s;
    return u"%1 %2 %3 ESCAPE '!'"_s.arg(c, matchCase ? u"LIKE"_s : u"ILIKE"_s,
                                        quoteLiteral(Value::text(pattern)));
}

} // namespace owl::postgres
