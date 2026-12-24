// SPDX-License-Identifier: GPL-3.0-or-later
#include "sqlitedialect.h"

#include "owl/core/completion.h"

#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <array>

using namespace Qt::StringLiterals;

namespace owl::sqlite {

namespace {
SqlLexerOptions sqliteOptions()
{
    SqlLexerOptions o;
    o.backtickIdentifiers = true;
    o.bracketIdentifiers = true;
    o.questionPlaceholders = true;
    o.namedPlaceholders = true;
    return o;
}
} // namespace

SqliteDialect::SqliteDialect()
    : SqlDialect(sqliteOptions())
{ }

bool SqliteDialect::allowedInTransaction(const QList<QStringView> &leadingWords) const
{
    if (leadingWords.isEmpty())
        return true;
    const QStringView first = leadingWords.first();
    return std::ranges::none_of(
        std::array{QLatin1StringView("VACUUM"), QLatin1StringView("ATTACH"),
                   QLatin1StringView("DETACH")},
        [first](QLatin1StringView w) { return first.compare(w, Qt::CaseInsensitive) == 0; });
}

TableEditFeatures SqliteDialect::tableEditFeatures() const
{
    return {.columns = true,
            .reorder = true,
            .keys = true,
            .foreignKeys = true,
            .checks = true,
            .comments = false};
}

namespace {

// An index part as CREATE INDEX takes it: a column quoted, a column with options (COLLATE, ASC /
// DESC) as it is, an expression in parentheses.
QString indexPart(const SqliteDialect &dialect, const TableDef &table, const QString &part)
{
    static const QRegularExpression plain(
        uR"(^("[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z_][A-Za-z0-9_$]*)(\s+(ASC|DESC|COLLATE\s+\S+))*$)"_s,
        QRegularExpression::CaseInsensitiveOption);
    QString p = part.trimmed();
    if (table.column(p))
        return dialect.quoteIdentifier(p);
    if (plain.match(p).hasMatch())
        return p;
    return u'(' + p + u')';
}

// A default ADD COLUMN takes: a constant (SQLite refuses CURRENT_* and expressions there).
bool constantDefault(const QString &expression)
{
    const QString e = expression.trimmed().toUpper();
    return !e.startsWith(u'(') && !e.startsWith(u"CURRENT_"_s);
}

bool mentions(const QString &text, const QString &name)
{
    return text.contains(QRegularExpression(u"\\b"_s + QRegularExpression::escape(name) + u"\\b"_s,
                                            QRegularExpression::CaseInsensitiveOption));
}

QString fkAction(const QString &action)
{
    const QString a = action.trimmed().toUpper();
    return a.isEmpty() || a == u"NO ACTION"_s ? QString() : a;
}

QString quoteList(const SqliteDialect &dialect, const QStringList &names)
{
    QStringList out;
    for (const QString &n : names)
        out << dialect.quoteIdentifier(n);
    return out.join(u", "_s);
}

// A column as CREATE TABLE and ADD COLUMN take it; a single INTEGER key is declared on it.
QString columnDefinition(const SqliteDialect &dialect, const ColumnDef &c, bool inlineKey,
                         bool autoincrement)
{
    QString out = dialect.quoteIdentifier(c.name);
    if (!c.type.trimmed().isEmpty())
        out += u' ' + c.type.trimmed();
    if (inlineKey)
        out += autoincrement ? u" PRIMARY KEY AUTOINCREMENT"_s : u" PRIMARY KEY"_s;
    if (!c.nullable && !inlineKey)
        out += u" NOT NULL"_s;
    if (!c.generatedExpr.isEmpty())
        out += u" GENERATED ALWAYS AS (%1) %2"_s.arg(
            c.generatedExpr, c.generatedStored ? u"STORED"_s : u"VIRTUAL"_s);
    else if (!c.defaultExpr.trimmed().isEmpty())
        out += u" DEFAULT "_s + c.defaultExpr.trimmed();
    if (!c.collation.isEmpty())
        out += u" COLLATE "_s + c.collation;
    return out;
}

Result<QString> createIndexSql(const SqliteDialect &dialect, const TableDef &table,
                               const IndexDef &index, const QString &onTable)
{
    if (index.columns.contains(u"<expression>"_s))
        return fail(DbError::Category::Unsupported,
                    u"Index “%1” is on an expression: it can be dropped here, not changed."_s.arg(
                        index.name));
    QStringList parts;
    for (const QString &part : index.columns)
        parts << indexPart(dialect, table, part);
    QString sql = u"CREATE %1INDEX %2.%3 ON %4 (%5)"_s.arg(
        index.unique ? u"UNIQUE "_s : QString(), dialect.quoteIdentifier(table.schema),
        dialect.quoteIdentifier(index.name), dialect.quoteIdentifier(onTable), parts.join(u", "_s));
    if (!index.predicate.trimmed().isEmpty())
        sql += u" WHERE "_s + index.predicate.trimmed();
    return sql;
}

// The CREATE TABLE of `change.after` under `name`: for the rebuild (decision 215) and a new table
// (decision 216). What the old table's text said (AUTOINCREMENT, unnamed checks, WITHOUT ROWID,
// STRICT) comes from `before.options`.
Result<QString> createTableSql(const SqliteDialect &dialect, const TableChange &change,
                               const QString &name)
{
    const TableDef &after = change.after;
    const QVariantMap &options = change.before.options;
    const bool withoutRowid = options.value(u"withoutRowid"_s).toBool();
    const QString autoincrementColumn = options.value(u"autoincrement"_s).toString();
    const QStringList unnamedChecks = options.value(u"unnamedChecks"_s).toStringList();
    QStringList lines;
    bool keyInline = false;
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const ColumnDef &c = after.columns.at(i);
        const QString &origin = change.origins.at(i);
        // A single INTEGER key is declared on its column: it stays the rowid.
        const bool inlineKey = !withoutRowid && after.primaryKey.size() == 1
            && after.primaryKey.first() == c.name
            && c.type.trimmed().compare(u"INTEGER"_s, Qt::CaseInsensitive) == 0;
        const bool autoincrement = inlineKey
            && ((!origin.isEmpty() && origin == autoincrementColumn)
                || (origin.isEmpty() && c.autoIncrement));
        if (origin.isEmpty() && c.autoIncrement && !inlineKey)
            return fail(
                DbError::Category::Unsupported,
                u"In SQLite only an INTEGER PRIMARY KEY column auto-increments (“%1”)."_s.arg(
                    c.name));
        keyInline = keyInline || inlineKey;
        lines << columnDefinition(dialect, c, inlineKey, autoincrement);
    }
    if (!after.primaryKey.isEmpty() && !keyInline)
        lines << u"PRIMARY KEY (%1)"_s.arg(quoteList(dialect, after.primaryKey));
    for (const ConstraintDef &u : after.uniques) {
        lines << (u.name.startsWith(u"sqlite_autoindex"_s)
                      ? QString()
                      : u"CONSTRAINT %1 "_s.arg(dialect.quoteIdentifier(u.name)))
                + u"UNIQUE (%1)"_s.arg(quoteList(dialect, u.columns));
    }
    for (qsizetype i = 0; i < after.checks.size(); ++i) {
        const ConstraintDef &c = after.checks.at(i);
        const bool unnamed
            = unnamedChecks.contains(c.name) && change.checkOrigins.value(i) == c.name;
        lines << (unnamed ? QString() : u"CONSTRAINT %1 "_s.arg(dialect.quoteIdentifier(c.name)))
                + u"CHECK (%1)"_s.arg(c.expression.trimmed());
    }
    for (const ForeignKeyDef &fk : after.foreignKeys) {
        QString line = u"FOREIGN KEY (%1) REFERENCES %2"_s.arg(
            quoteList(dialect, fk.columns), dialect.quoteIdentifier(fk.refTable));
        if (std::ranges::any_of(fk.refColumns, [](const QString &c) { return !c.isEmpty(); }))
            line += u" (%1)"_s.arg(quoteList(dialect, fk.refColumns));
        if (const QString a = fkAction(fk.onUpdate); !a.isEmpty())
            line += u" ON UPDATE "_s + a;
        if (const QString a = fkAction(fk.onDelete); !a.isEmpty())
            line += u" ON DELETE "_s + a;
        lines << line;
    }
    QStringList tableOptions;
    if (withoutRowid)
        tableOptions << u"WITHOUT ROWID"_s;
    if (options.value(u"strict"_s).toBool())
        tableOptions << u"STRICT"_s;
    return u"CREATE TABLE %1.%2 (\n    %3\n)%4"_s.arg(
        dialect.quoteIdentifier(after.schema), dialect.quoteIdentifier(name),
        lines.join(u",\n    "_s),
        tableOptions.isEmpty() ? QString() : u' ' + tableOptions.join(u", "_s));
}

// A new table (decision 216): CREATE TABLE, then its indexes, in one transaction.
Result<DdlPlan> createTable(const SqliteDialect &dialect, const TableChange &change)
{
    const TableDef &after = change.after;
    if (!after.comment.isEmpty() || std::ranges::any_of(after.columns, [](const ColumnDef &c) {
            return !c.comment.isEmpty();
        }))
        return fail(DbError::Category::Unsupported, u"SQLite doesn't store comments."_s);
    DdlPlan plan;
    plan.transactional = true;
    const auto add = [&plan](const QString &sql) {
        plan.steps.append(
            DdlStep{.sql = sql, .destructive = false, .note = {}, .failIfRows = false});
    };
    Result<QString> create = createTableSql(dialect, change, after.name);
    if (!create)
        return fail(create.error());
    add(*create);
    for (const IndexDef &index : after.indexes) {
        if (after.isConstraintIndex(index))
            continue;
        Result<QString> sql = createIndexSql(dialect, after, index, after.name);
        if (!sql)
            return fail(sql.error());
        add(*sql);
    }
    return plan;
}

} // namespace

Result<DdlPlan> SqliteDialect::tableChanges(const TableChange &change) const
{
    if (Result<void> ok = checkTableChange(change, false); !ok)
        return fail(ok.error());
    const TableDef &before = change.before;
    const TableDef &after = change.after;
    const auto unsupported = [](const QString &message) {
        return fail(DbError::Category::Unsupported, message);
    };
    if (change.creates())
        return createTable(*this, change);
    if (after.schema != before.schema)
        return unsupported(u"Moving a table to another database is not supported."_s);
    bool commented = after.comment != before.comment;
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const ColumnDef *was = before.column(change.origins.at(i));
        commented = commented || after.columns.at(i).comment != (was ? was->comment : QString());
    }
    if (commented)
        return unsupported(u"SQLite doesn't store comments."_s);

    const TableObjectChanges objects = tableObjectChanges(change);
    const QString schema = quoteIdentifier(before.schema);
    const QString table = schema + u'.' + quoteIdentifier(before.name);
    const auto indexSql = [&](const IndexDef &index, const QString &onTable) {
        return createIndexSql(*this, after, index, onTable);
    };

    // Native ALTER TABLE is enough unless something needs the rebuild (decision 215).
    bool rebuild = !objects.dropPrimary.isEmpty() || objects.addPrimary
        || !objects.renamePrimary.first.isEmpty() || !objects.dropUniques.isEmpty()
        || !objects.addUniques.isEmpty() || !objects.renameUniques.isEmpty()
        || !objects.dropForeignKeys.isEmpty() || !objects.addForeignKeys.isEmpty()
        || !objects.renameForeignKeys.isEmpty() || !objects.dropChecks.isEmpty()
        || !objects.addChecks.isEmpty() || !objects.renameChecks.isEmpty();
    QStringList dropped;
    for (const ColumnDef &c : before.columns) {
        if (change.origins.contains(c.name))
            continue;
        dropped << c.name;
        // DROP COLUMN refuses a column in a key, a kept index, a foreign key, a check or a
        // generated expression.
        bool used = before.primaryKey.contains(c.name)
            || std::ranges::any_of(
                        before.uniques,
                        [&](const ConstraintDef &u) { return u.columns.contains(c.name); })
            || std::ranges::any_of(
                        before.foreignKeys,
                        [&](const ForeignKeyDef &f) { return f.columns.contains(c.name); })
            || std::ranges::any_of(
                        before.checks,
                        [&](const ConstraintDef &k) { return mentions(k.expression, c.name); })
            || std::ranges::any_of(before.columns, [&](const ColumnDef &o) {
                        return mentions(o.generatedExpr, c.name);
                    });
        for (const IndexDef &i : before.indexes) {
            const bool goes = std::ranges::any_of(
                objects.dropIndexes, [&](const IndexDef &d) { return d.name == i.name; });
            used = used || (!goes && !before.isConstraintIndex(i) && i.columns.contains(c.name));
        }
        rebuild = rebuild || used || !c.generatedExpr.isEmpty();
    }
    QStringList keptBefore;
    for (const ColumnDef &c : before.columns) {
        if (change.origins.contains(c.name))
            keptBefore << c.name;
    }
    QStringList keptAfter;
    bool seenNew = false;
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const ColumnDef &now = after.columns.at(i);
        const QString &origin = change.origins.at(i);
        if (origin.isEmpty()) {
            seenNew = true;
            // ADD COLUMN: no stored generated column, no AUTOINCREMENT, NOT NULL only with a
            // default, constant defaults only.
            rebuild = rebuild || (!now.generatedExpr.isEmpty() && now.generatedStored)
                || now.autoIncrement || (!now.nullable && now.defaultExpr.trimmed().isEmpty())
                || !constantDefault(now.defaultExpr);
            continue;
        }
        keptAfter << origin;
        rebuild = rebuild || seenNew; // an existing column after a new one
        const ColumnDef *was = before.column(origin);
        if (!was)
            continue;
        rebuild = rebuild || now.type.trimmed() != was->type.trimmed()
            || now.nullable != was->nullable
            || now.defaultExpr.trimmed() != was->defaultExpr.trimmed()
            || now.autoIncrement != was->autoIncrement || now.generatedExpr != was->generatedExpr
            || now.generatedStored != was->generatedStored || now.collation != was->collation;
    }
    rebuild = rebuild || keptAfter != keptBefore;

    const QString droppedNote = dropped.isEmpty()
        ? QString()
        : u"Deletes column(s) %1 and their values."_s.arg(dropped.join(u", "_s));

    DdlPlan plan;
    plan.transactional = true;
    if (!rebuild) {
        const auto add = [&plan](const QString &sql) {
            plan.steps.append(
                DdlStep{.sql = sql, .destructive = false, .note = {}, .failIfRows = false});
        };
        QList<IndexDef> creates = objects.addIndexes;
        for (const IndexDef &i : objects.dropIndexes)
            add(u"DROP INDEX %1.%2"_s.arg(schema, quoteIdentifier(i.name)));
        for (const auto &[from, to] : objects.renameIndexes) { // no ALTER INDEX in SQLite
            add(u"DROP INDEX %1.%2"_s.arg(schema, quoteIdentifier(from)));
            const auto now = std::ranges::find(after.indexes, to, &IndexDef::name);
            if (now != after.indexes.end())
                creates << *now;
        }
        for (qsizetype i = 0; i < after.columns.size(); ++i) {
            const QString &origin = change.origins.at(i);
            if (!origin.isEmpty() && origin != after.columns.at(i).name)
                add(u"ALTER TABLE %1 RENAME COLUMN %2 TO %3"_s.arg(
                    table, quoteIdentifier(origin), quoteIdentifier(after.columns.at(i).name)));
        }
        for (const QString &name : dropped)
            plan.steps.append(
                DdlStep{.sql = u"ALTER TABLE %1 DROP COLUMN %2"_s.arg(table, quoteIdentifier(name)),
                        .destructive = true,
                        .note = u"Deletes column “%1” and its values."_s.arg(name),
                        .failIfRows = false});
        for (qsizetype i = 0; i < after.columns.size(); ++i) {
            if (change.origins.at(i).isEmpty())
                add(u"ALTER TABLE %1 ADD COLUMN %2"_s.arg(
                    table, columnDefinition(*this, after.columns.at(i), false, false)));
        }
        for (const IndexDef &index : creates) {
            Result<QString> sql = indexSql(index, before.name);
            if (!sql)
                return fail(sql.error());
            add(*sql);
        }
        if (after.name != before.name)
            add(u"ALTER TABLE %1 RENAME TO %2"_s.arg(table, quoteIdentifier(after.name)));
        return plan;
    }

    // The rebuild (https://sqlite.org/lang_altertable.html#otheralter).
    if (!before.options.value(u"definitionParsed"_s).toBool())
        return unsupported(u"This table's CREATE TABLE text couldn't be read completely, so it "
                           u"isn't rebuilt (its checks or generated columns could be lost)."_s);
    plan.settings = {{.read = u"PRAGMA foreign_keys"_s,
                      .set = u"PRAGMA foreign_keys = OFF"_s,
                      .restore = u"PRAGMA foreign_keys = %1"_s},
                     {.read = u"PRAGMA legacy_alter_table"_s,
                      .set = u"PRAGMA legacy_alter_table = ON"_s,
                      .restore = u"PRAGMA legacy_alter_table = %1"_s}};
    const auto add = [&plan](const QString &sql) {
        plan.steps.append(
            DdlStep{.sql = sql, .destructive = false, .note = {}, .failIfRows = false});
    };
    const QString temp = u"owl_new_"_s + before.name;
    Result<QString> create = createTableSql(*this, change, temp);
    if (!create)
        return fail(create.error());
    add(*create);

    // Rows: the surviving columns (generated ones compute themselves).
    QStringList targets;
    QStringList sources;
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const ColumnDef &c = after.columns.at(i);
        const QString &origin = change.origins.at(i);
        const ColumnDef *was = before.column(origin);
        if (!was || !c.generatedExpr.isEmpty() || !was->generatedExpr.isEmpty())
            continue;
        targets << quoteIdentifier(c.name);
        sources << quoteIdentifier(origin);
    }
    if (!targets.isEmpty())
        add(u"INSERT INTO %1.%2 (%3) SELECT %4 FROM %5"_s.arg(
            schema, quoteIdentifier(temp), targets.join(u", "_s), sources.join(u", "_s), table));
    QStringList lost;
    if (!droppedNote.isEmpty())
        lost << droppedNote;
    if (!objects.dropPrimary.isEmpty() && !objects.addPrimary)
        lost << u"Drops the primary key: rows are no longer identified by it."_s;
    for (const ConstraintDef &u : objects.dropUniques) {
        if (std::ranges::none_of(objects.addUniques,
                                 [&](const ConstraintDef &a) { return a.name == u.name; }))
            lost << u"Drops unique key “%1”: its values may repeat."_s.arg(u.name);
    }
    plan.steps.append(DdlStep{.sql = u"DROP TABLE %1"_s.arg(table),
                              .destructive = !lost.isEmpty() || targets.isEmpty(),
                              .note = targets.isEmpty()
                                  ? u"Deletes every row: no column keeps its values."_s
                                  : lost.join(u' '),
                              .failIfRows = false});
    add(u"ALTER TABLE %1.%2 RENAME TO %3"_s.arg(schema, quoteIdentifier(temp),
                                                quoteIdentifier(before.name)));
    add(u"PRAGMA legacy_alter_table = OFF"_s);

    // Indexes and triggers went with the old table: as they were when unchanged, else anew.
    QHash<QString, QString> renamed;
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        if (!change.origins.at(i).isEmpty())
            renamed.insert(change.origins.at(i), after.columns.at(i).name);
    }
    for (qsizetype i = 0; i < after.indexes.size(); ++i) {
        const IndexDef &index = after.indexes.at(i);
        if (after.isConstraintIndex(index))
            continue;
        const QString origin = change.indexOrigins.value(i);
        const auto was = std::ranges::find(before.indexes, origin, &IndexDef::name);
        const bool asItWas = !origin.isEmpty() && was != before.indexes.end()
            && !before.isConstraintIndex(*was) && *was == index && !was->definition.isEmpty()
            && std::ranges::none_of(was->columns,
                                    [&](const QString &c) { return renamed.value(c, c) != c; });
        if (asItWas) {
            add(was->definition);
            continue;
        }
        if (!origin.isEmpty() && was != before.indexes.end() && before.isConstraintIndex(*was))
            continue; // a key's index: the table constraint makes it
        Result<QString> sql = indexSql(index, before.name);
        if (!sql)
            return fail(sql.error());
        add(*sql);
    }
    for (const TriggerDef &trigger : before.triggers)
        add(trigger.definition);
    if (after.name != before.name)
        add(u"ALTER TABLE %1 RENAME TO %2"_s.arg(table, quoteIdentifier(after.name)));
    plan.steps.append(DdlStep{
        .sql = u"PRAGMA %1.foreign_key_check(%2)"_s.arg(schema, quoteIdentifier(after.name)),
        .destructive = false,
        .note = u"Rows break a foreign key after the change, so nothing was applied."_s,
        .failIfRows = true});
    return plan;
}

ObjectEditFeatures SqliteDialect::objectEditFeatures() const
{
    return {.dropCascade = false,
            .views = true,
            .viewComments = false,
            .checkOption = false,
            .securityBarrier = false,
            .securityInvoker = false,
            .algorithm = false,
            .definer = false,
            .replaceView = false,
            .materializedViews = false,
            .routines = false,
            .routineOptions = false,
            .routineCharacteristics = false,
            .replaceRoutine = false,
            .routineRename = false,
            .routineOverloads = false,
            .triggers = true,
            .triggerFunction = false,
            .triggerEvents = false,
            .triggerTruncate = false,
            .triggerStatements = false,
            .triggerWhen = true,
            .triggerColumns = true,
            .triggerEnable = false,
            .triggerTransitionTables = false,
            .triggerComments = false,
            .triggerOrder = false,
            .triggerDefiner = false,
            .triggerRename = false,
            .events = false,
            .triggerInsteadOf = true,
            .sequences = false,
            .sequenceTypes = false,
            .sequenceOwner = false};
}

Result<DdlPlan> SqliteDialect::triggerChanges(const TriggerChange &change) const
{
    if (Result<void> ok = checkTriggerChange(change, objectEditFeatures()); !ok)
        return fail(ok.error());
    const TriggerDef &before = change.before;
    const TriggerDef &after = change.after;
    if (!after.comment.isEmpty())
        return fail(DbError::Category::Unsupported, u"SQLite triggers have no comments."_s);
    if (!change.creates() && after == before)
        return DdlPlan{};
    // CREATE TRIGGER "main"."t" … ON "table": the table is in the trigger's database, unqualified.
    QStringList events;
    const QString &event = after.events.first();
    events << (event == u"UPDATE" && !after.updateColumns.isEmpty()
                   ? u"UPDATE OF "_s + quoteList(*this, after.updateColumns)
                   : event);
    QString sql = u"CREATE TRIGGER %1.%2 %3 %4 ON %5\nFOR EACH ROW"_s.arg(
        quoteIdentifier(after.schema), quoteIdentifier(after.name), after.timing, events.first(),
        quoteIdentifier(after.table));
    if (!after.when.trimmed().isEmpty())
        sql += u"\nWHEN "_s + after.when.trimmed();
    QString body = after.body.trimmed();
    if (!body.endsWith(u';'))
        body += u';';
    sql += u"\nBEGIN\n"_s + body + u"\nEND"_s;
    // No ALTER TRIGGER: every change drops it and creates it again, in one transaction.
    DdlPlan plan;
    plan.transactional = true;
    if (!change.creates())
        plan.steps << DdlStep{.sql = u"DROP TRIGGER %1.%2"_s.arg(quoteIdentifier(before.schema),
                                                                 quoteIdentifier(before.name)),
                              .destructive = false,
                              .note = {},
                              .failIfRows = false};
    plan.steps << DdlStep{.sql = sql, .destructive = false, .note = {}, .failIfRows = false};
    return plan;
}

Result<DdlPlan> SqliteDialect::viewChanges(const ViewChange &change) const
{
    if (Result<void> ok = checkViewChange(change); !ok)
        return fail(ok.error());
    const ViewDef &before = change.before;
    const ViewDef &after = change.after;
    if (!after.checkOption.isEmpty())
        return fail(DbError::Category::Unsupported, u"SQLite views have no check option."_s);
    if (after.comment != before.comment && !after.comment.isEmpty())
        return fail(DbError::Category::Unsupported, u"SQLite views have no comments."_s);
    const auto name = [this](const ViewDef &v) {
        return quoteIdentifier(v.schema) + u'.' + quoteIdentifier(v.name);
    };
    QString query = after.query.trimmed();
    while (query.endsWith(u';'))
        query = query.chopped(1).trimmed();
    QString create = u"CREATE VIEW "_s + name(after);
    if (!after.columnNames.isEmpty())
        create += u" (%1)"_s.arg(quoteList(*this, after.columnNames));
    create += u" AS\n"_s + query;
    const auto plain = [](const QString &sql) {
        return DdlStep{.sql = sql, .destructive = false, .note = {}, .failIfRows = false};
    };

    DdlPlan plan;
    plan.transactional = true;
    if (change.creates()) {
        plan.steps << plain(create);
        return plan;
    }
    const bool changed = change.recreate || after.name != before.name
        || after.query.trimmed() != before.query.trimmed()
        || after.columnNames != before.columnNames;
    if (!changed)
        return plan;
    const bool renamed = after.name != before.name;
    DdlStep drop = plain(u"DROP VIEW "_s + name(before));
    if (renamed && !before.triggers.isEmpty()) {
        drop.destructive = true;
        drop.note = u"Drops the %1 trigger(s) on view %2: they name it by its old name"_s.arg(
            QString::number(before.triggers.size()), before.name);
    }
    plan.steps << drop << plain(create);
    if (!renamed) {
        for (const QString &trigger : before.triggers)
            plan.steps << plain(trigger);
    }
    return plan;
}

QStringList SqliteDialect::completionKeywords(QStringView where) const
{
    namespace c = completion;
    if (where == c::Start)
        return {u"PRAGMA"_s, u"ATTACH DATABASE"_s, u"DETACH DATABASE"_s,
                u"VACUUM"_s, u"REPLACE INTO"_s,    u"INSERT OR REPLACE INTO"_s};
    if (where == c::From)
        return {u"FULL JOIN"_s, u"OFFSET"_s};
    if (where == c::Condition)
        return {u"GLOB"_s};
    if (where == c::OrderBy)
        return {u"NULLS FIRST"_s, u"NULLS LAST"_s};
    if (where == c::Set || where == c::Delete)
        return {u"RETURNING"_s};
    if (where == c::Values)
        return {u"ON CONFLICT"_s, u"RETURNING"_s};
    return {};
}

QList<CompletionFunction> SqliteDialect::completionFunctions() const
{
    static const QList<CompletionFunction> functions
        = loadCompletionFunctions(u":/owlsql/drivers/sqlite/functions.json"_s);
    return functions;
}

QString SqliteDialect::findTextCondition(QStringView column, ValueKind kind, const QString &text,
                                         TextMatch match, bool matchCase) const
{
    const QString c = quoteIdentifier(column);
    const QString literal = quoteLiteral(Value::text(text));
    if (match == TextMatch::Exact) {
        if (!matchCase)
            return u"lower(%1) = lower(%2)"_s.arg(c, literal);
        // Other kinds compare as text: 42 = '42' is false where no type affinity converts it.
        return kind == ValueKind::Text ? u"%1 = %2"_s.arg(c, literal)
                                       : u"CAST(%1 AS TEXT) = %2"_s.arg(c, literal);
    }
    if (matchCase) {
        if (match == TextMatch::Contains)
            return u"instr(%1, %2) > 0"_s.arg(c, literal);
        // substr() counts characters (code points), as toUcs4() does.
        return u"substr(%1, 1, %2) = %3"_s.arg(c, QString::number(text.toUcs4().size()), literal);
    }
    const QString pattern
        = (match == TextMatch::Contains ? u"%"_s : QString()) + escapeLike(text) + u"%"_s;
    return u"%1 LIKE %2 ESCAPE '!'"_s.arg(c, quoteLiteral(Value::text(pattern)));
}

} // namespace owl::sqlite
