// SPDX-License-Identifier: GPL-3.0-or-later
#include "import/csvimport.h"

#include "appcontext.h"
#include "owl/core/catalog.h"
#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/dialect.h"
#include "resultmodel.h"
#include "session.h"
#include "sessionmanager.h"

#include <QDate>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <optional>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr int MaxRowsPerStatement = 500;
constexpr qint64 SampleBytes = qint64{64} * 1024;

int g_imports = 0; // for the connections' ids

// A name as matched against a header: case, `_` and spaces ignored.
QString matchKey(const QString &name)
{
    QString out = name.trimmed().toLower();
    out.remove(u'_');
    out.remove(u' ');
    return out;
}

// A field's text as the column's value (the grid's paste rules, decision 105). MySQL's BOOLEAN is
// tinyint(1), an integer to the catalog: its boolean words become 1 / 0.
Value convert(const ColumnInfo &column, const QString &text)
{
    if (column.kind == ValueKind::Int
        && column.nativeType.startsWith(u"tinyint(1)"_s, Qt::CaseInsensitive)) {
        ColumnInfo asBool = column;
        asBool.kind = ValueKind::Bool;
        if (const Value b = ResultModel::parseInput(asBool, text); b.kind() == ValueKind::Bool)
            return Value::fromInt(b.toBool() ? 1 : 0);
    }
    return ResultModel::parseInput(column, text);
}

bool required(const ColumnDef &c)
{
    return !c.nullable && c.defaultExpr.isEmpty() && !c.autoIncrement && c.generatedExpr.isEmpty();
}

// The kind of a new table's column, from its type as written, for converting its values: what
// isn't a number or boolean goes as text and the server converts it.
ValueKind kindOfType(const QString &type)
{
    const QString t = type.trimmed().toLower();
    if (t.startsWith(u"bool"_s))
        return ValueKind::Bool;
    for (const QLatin1StringView prefix : {"int"_L1, "bigint"_L1, "smallint"_L1, "tinyint"_L1,
                                           "mediumint"_L1, "serial"_L1, "bigserial"_L1})
        if (t.startsWith(prefix))
            return ValueKind::Int;
    if (t.startsWith(u"numeric"_s) || t.startsWith(u"decimal"_s))
        return ValueKind::Decimal;
    if (t.startsWith(u"real"_s) || t.startsWith(u"double"_s) || t.startsWith(u"float"_s))
        return ValueKind::Double;
    return ValueKind::Unknown;
}

// A whole number as written in a file: digits after an optional sign, without leading zeros.
bool isWhole(QStringView v)
{
    if (v.startsWith(u'-') || v.startsWith(u'+'))
        v = v.mid(1);
    if (v.isEmpty() || (v.size() > 1 && v.front() == u'0'))
        return false;
    return std::ranges::all_of(v, [](QChar c) { return c >= u'0' && c <= u'9'; });
}

// The path of the schema (or else the database) a path is in: where a new table's types come
// from (TableStructure's choicesPath()).
ObjectPath choicesPathOf(const ObjectPath &path)
{
    ObjectPath out;
    for (const ObjectRef &part : path.parts) {
        out.parts << part;
        if (part.kind == kind::Schema)
            return out;
    }
    out.parts = path.parts.first(std::min<qsizetype>(1, path.parts.size()));
    return out;
}

// A table column the INSERT names, and where its value comes from.
struct Target
{
    QString name;
    ColumnInfo info; // for the text → value conversion
    int source = CsvImport::Null; // a CSV column's index, or Null
};

} // namespace

// A column the INSERT writes, from a CSV column or NULL.
struct CsvImport::Column
{
    QString name;
    int source = Null;
    QString type; // a new table's column type; empty for an existing table's
};

// What the worker's task reports back.
struct CsvImport::Outcome
{
    State state = State::Finished;
    QString error;
    qint64 errorLine = 0;
    qint64 rows = 0;
    qint64 line = 0;
};

CsvImport::CsvImport(QObject *parent)
    : CsvImport(AppContext::current()->sessionManager(), parent)
{ }

CsvImport::CsvImport(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
{ }

CsvImport::~CsvImport()
{
    if (m_cancel)
        m_cancel->store(true);
    release();
}

void CsvImport::setSessionId(const QString &id)
{
    if (id == m_sessionId)
        return;
    m_sessionId = id;
    emit targetChanged();
}

void CsvImport::setDatabase(const QString &database)
{
    if (database == m_database)
        return;
    m_database = database;
    emit targetChanged();
}

void CsvImport::setTable(const QVariantList &table)
{
    if (table == m_table)
        return;
    m_table = table;
    m_columns.clear();
    emit targetChanged();
    emit columnsChanged();
}

void CsvImport::setFile(const QString &file)
{
    if (file == m_file)
        return;
    m_file = file;
    emit fileChanged();
}

void CsvImport::setOptions(const QVariantMap &options)
{
    if (options == m_options)
        return;
    m_options = options;
    emit fileChanged();
}

void CsvImport::setMapping(const QVariantMap &mapping)
{
    if (mapping == m_mapping)
        return;
    m_mapping = mapping;
    emit mappingChanged();
}

void CsvImport::setCreateTable(bool on)
{
    if (on == m_createTable)
        return;
    m_createTable = on;
    emit targetChanged();
}

void CsvImport::setNewColumns(const QVariantList &columns)
{
    if (columns == m_newColumns)
        return;
    m_newColumns = columns;
    emit mappingChanged();
}

void CsvImport::setPrimaryKey(const QString &column)
{
    if (column == m_primaryKey)
        return;
    m_primaryKey = column;
    emit mappingChanged();
}

void CsvImport::setDeleteFirst(bool on)
{
    if (on == m_deleteFirst)
        return;
    m_deleteFirst = on;
    emit mappingChanged();
}

qint64 CsvImport::elapsedMs() const
{
    return isRunning() && m_timer.isValid() ? m_timer.elapsed() : m_finalElapsed;
}

Session *CsvImport::session() const
{
    return m_sessions ? m_sessions->session(m_sessionId) : nullptr;
}

QString CsvImport::driverId() const
{
    const Session *s = session();
    return s && s->driver() ? s->driver()->id() : QString();
}

QList<CsvImport::Column> CsvImport::targetColumns() const
{
    QList<Column> out;
    if (m_createTable) {
        for (const QVariant &v : m_newColumns) {
            const QVariantMap c = v.toMap();
            out << Column{.name = c.value(u"name"_s).toString(),
                          .source = c.value(u"source"_s, static_cast<int>(Null)).toInt(),
                          .type = c.value(u"type"_s).toString()};
        }
        return out;
    }
    for (const QVariant &v : m_columns) {
        const QString name = v.toMap().value(u"name"_s).toString();
        const int source = m_mapping.value(name, static_cast<int>(Default)).toInt();
        if (source != Default)
            out << Column{.name = name, .source = source, .type = {}};
    }
    return out;
}

CsvFormat CsvImport::format() const
{
    CsvFormat f;
    const QString delimiter = m_options.value(u"delimiter"_s).toString();
    if (delimiter == u"tab"_s || delimiter == u"\t"_s)
        f.delimiter = u'\t';
    else if (!delimiter.isEmpty())
        f.delimiter = delimiter.at(0);
    if (const QString quote = m_options.value(u"quote"_s).toString(); !quote.isEmpty())
        f.quote = quote.at(0);
    if (const QString encoding = m_options.value(u"encoding"_s).toString(); !encoding.isEmpty())
        f.encoding = encoding;
    f.header = m_options.value(u"header"_s, true).toBool();
    f.skipLines = qMax(0, m_options.value(u"skipLines"_s).toInt());
    return f;
}

QVariantMap CsvImport::detect() const
{
    QFile in(m_file);
    if (!in.open(QIODevice::ReadOnly))
        return {};
    const CsvFormat f = CsvReader::detect(in.read(SampleBytes));
    return {{u"delimiter"_s, f.delimiter == u'\t' ? u"tab"_s : QString(f.delimiter)},
            {u"quote"_s, QString(f.quote)},
            {u"encoding"_s, f.encoding},
            {u"header"_s, f.header}};
}

QVariantMap CsvImport::preview(int rows)
{
    QVariantMap out;
    QFile in(m_file);
    QStringList columns;
    QVariantList records;
    QVariantList lines;
    QString error;
    if (!in.open(QIODevice::ReadOnly)) {
        error = tr("Can't read %1: %2").arg(m_file, in.errorString());
    } else {
        const CsvFormat f = format();
        CsvReader reader(&in, f);
        if (!reader.isValid())
            error = tr("Unknown encoding: %1").arg(f.encoding);
        QStringList fields;
        bool first = true;
        qsizetype width = 0;
        while (error.isEmpty() && records.size() < rows && reader.next(fields)) {
            if (fields.size() == 1 && fields.first().isEmpty())
                continue; // an empty line
            if (first && f.header) {
                first = false;
                columns = fields;
                continue;
            }
            first = false;
            width = qMax(width, fields.size());
            records << QVariant(fields);
            lines << reader.line();
        }
        if (error.isEmpty())
            error = reader.error();
        for (qsizetype i = columns.size(); i < width; ++i)
            columns << tr("Column %1").arg(i + 1);
    }
    if (columns != m_csvColumns) {
        m_csvColumns = columns;
        emit fileChanged();
    }
    out.insert(u"columns"_s, columns);
    out.insert(u"rows"_s, records);
    out.insert(u"lines"_s, lines);
    out.insert(u"error"_s, error);
    return out;
}

void CsvImport::loadTable()
{
    Session *s = session();
    ConnectionWorker *worker
        = s ? s->workerFor(ObjectPath::fromVariant(m_table).find(kind::Database)) : nullptr;
    if (!worker || m_table.isEmpty())
        return;
    QPointer<CsvImport> self(this);
    const ObjectPath path = ObjectPath::fromVariant(m_table);
    const QVariantList table = m_table;
    worker->runTask([self, worker, path, table](IConnection *c) {
        Result<TableDef> def = c->catalog().table(path);
        QVariantList columns;
        if (def) {
            for (const ColumnDef &col : std::as_const(def->columns)) {
                columns << QVariantMap{
                    {u"name"_s, col.name},
                    {u"type"_s, col.type},
                    {u"kind"_s, static_cast<int>(col.kind)},
                    {u"nullable"_s, col.nullable},
                    {u"hasDefault"_s, !col.defaultExpr.isEmpty() || col.autoIncrement},
                    {u"generated"_s, !col.generatedExpr.isEmpty()},
                    {u"required"_s, required(col)}};
            }
        }
        QMetaObject::invokeMethod(
            worker,
            [self, table, columns] {
                if (!self || self->m_table != table)
                    return;
                self->m_columns = columns;
                emit self->columnsChanged();
                if (self->m_mapping.isEmpty())
                    self->setMapping(self->autoMapping());
            },
            Qt::QueuedConnection);
    });
}

QVariantMap CsvImport::autoMapping() const
{
    QVariantMap out;
    QHash<QString, int> byName;
    for (int i = 0; i < m_csvColumns.size(); ++i)
        byName.insert(matchKey(m_csvColumns.at(i)), i);
    const bool header = format().header;
    int position = 0;
    for (const QVariant &v : m_columns) {
        const QVariantMap column = v.toMap();
        const QString name = column.value(u"name"_s).toString();
        int source = Default;
        if (column.value(u"generated"_s).toBool())
            source = Default;
        else if (header)
            source = byName.value(matchKey(name), Default);
        else if (position < m_csvColumns.size())
            source = position;
        ++position;
        out.insert(name, source);
    }
    return out;
}

QStringList CsvImport::problems() const
{
    QStringList out;
    if (m_createTable) {
        if (m_table.isEmpty() || ObjectPath::fromVariant(m_table).last().name.trimmed().isEmpty())
            out << tr("Name the new table.");
        else if (m_newColumns.isEmpty())
            out << tr("No column is imported.");
        else if (const Result<DdlPlan> p = plan(); !p)
            out << p.error().message;
        return out;
    }
    bool any = false;
    for (const QVariant &v : m_columns) {
        const QVariantMap column = v.toMap();
        const QString name = column.value(u"name"_s).toString();
        const int source = m_mapping.value(name, static_cast<int>(Default)).toInt();
        if (source != Default)
            any = true;
        if (source == Default && column.value(u"required"_s).toBool())
            out << tr("%1 needs a value: it has no default and can't be NULL.").arg(name);
    }
    if (!any && !m_columns.isEmpty())
        out << tr("No column is imported.");
    return out;
}

bool CsvImport::convertible(const QString &column, const QString &text) const
{
    if (text.isEmpty() && m_options.value(u"emptyIsNull"_s, true).toBool())
        return true;
    if (const QString nullText = m_options.value(u"nullText"_s).toString();
        !nullText.isEmpty() && text == nullText)
        return true;
    for (const QVariant &v : m_createTable ? m_newColumns : m_columns) {
        const QVariantMap c = v.toMap();
        if (c.value(u"name"_s).toString() != column)
            continue;
        ColumnInfo info;
        info.nativeType = c.value(u"type"_s).toString();
        info.kind = m_createTable ? kindOfType(info.nativeType)
                                  : static_cast<ValueKind>(c.value(u"kind"_s).toInt());
        switch (info.kind) {
        case ValueKind::Int:
        case ValueKind::UInt:
        case ValueKind::Double:
        case ValueKind::Decimal:
        case ValueKind::Bool:
        case ValueKind::Bytes:
            return convert(info, text).kind() != ValueKind::Text;
        default:
            return true;
        }
    }
    return true;
}

QString CsvImport::statementPreview() const
{
    const Session *s = session();
    if (!s || !s->driver() || m_table.isEmpty())
        return {};
    const IDialect &d = s->driver()->dialect();
    const bool dollar = s->driver()->id() == u"postgres"_s;
    QStringList names;
    QStringList marks;
    for (const Column &c : targetColumns()) {
        names << d.quoteIdentifier(c.name);
        marks << (dollar ? u"$%1"_s.arg(marks.size() + 1) : u"?"_s);
    }
    if (names.isEmpty())
        return {};
    return u"INSERT INTO %1 (%2) VALUES (%3)"_s.arg(
        d.qualifiedName(ObjectPath::fromVariant(m_table)), names.join(u", "_s),
        marks.join(u", "_s));
}

QString CsvImport::identifier(const QString &text, const QString &fallback)
{
    QString out;
    for (const QChar c : text.trimmed().toLower()) {
        if (c.isLetterOrNumber())
            out += c;
        else if (!out.endsWith(u'_'))
            out += u'_';
    }
    while (out.startsWith(u'_'))
        out.remove(0, 1);
    while (out.endsWith(u'_'))
        out.chop(1);
    return out.isEmpty() ? fallback : out;
}

QString CsvImport::inferType(const QString &driverId, const QStringList &values)
{
    const bool mysql = driverId == u"mysql"_s;
    const bool sqlite = driverId == u"sqlite"_s;
    const auto text = [&](qsizetype longest) {
        if (mysql)
            return longest <= 255 ? u"varchar(255)"_s : u"text"_s;
        return sqlite ? u"TEXT"_s : u"text"_s;
    };
    qsizetype longest = 0;
    for (const QString &v : values)
        longest = qMax(longest, v.size());
    if (values.isEmpty())
        return text(longest);

    bool whole = true;
    bool fitsInt = true;
    bool fitsBigint = true;
    bool decimal = true;
    qsizetype digits = 0; // before the point
    qsizetype scale = 0; // after it
    bool boolean = true;
    bool date = true;
    bool timestamp = true;
    bool fraction = false; // timestamps with fractions of seconds
    static const QStringList words{u"true"_s, u"false"_s, u"t"_s, u"f"_s, u"yes"_s, u"no"_s};
    for (const QString &v : values) {
        if (whole && !isWhole(v)) {
            whole = false;
        } else if (whole) {
            bool ok = false;
            const qlonglong n = v.toLongLong(&ok);
            fitsBigint = fitsBigint && ok;
            fitsInt = fitsInt && ok && n >= std::numeric_limits<qint32>::min()
                && n <= std::numeric_limits<qint32>::max();
        }
        if (decimal) {
            const qsizetype point = v.indexOf(u'.');
            QStringView intPart = QStringView(v).left(point < 0 ? v.size() : point);
            const QStringView fracPart = point < 0 ? QStringView() : QStringView(v).mid(point + 1);
            const bool signedPart = intPart.startsWith(u'-') || intPart.startsWith(u'+');
            const QStringView unsignedPart = signedPart ? intPart.mid(1) : intPart;
            const bool fracDigits
                = std::ranges::all_of(fracPart, [](QChar c) { return c >= u'0' && c <= u'9'; });
            // "0.5", "12", "-3.25"; not ".5", "1.", "1e5" or "007".
            decimal = fracDigits && (point < 0 || !fracPart.isEmpty())
                && (isWhole(intPart) || unsignedPart == u"0"_s);
            if (decimal) {
                digits = qMax(digits, unsignedPart.size());
                scale = qMax(scale, fracPart.size());
            }
        }
        if (boolean)
            boolean = words.contains(v.toLower());
        const bool isDate = v.size() == 10 && QDate::fromString(v, Qt::ISODate).isValid();
        if (date)
            date = isDate;
        if (timestamp && !isDate) {
            // "2024-05-01 10:30", "2024-05-01T10:30:00.250"; with an offset it stays text.
            QString t = v;
            if (t.size() > 10 && t.at(10) == u' ')
                t[10] = u'T';
            const QStringView time = QStringView(t).mid(11);
            const bool offset = time.contains(u'Z') || time.contains(u'+') || time.contains(u'-');
            timestamp = t.size() >= 16 && t.at(10) == u'T' && !offset
                && QDateTime::fromString(t, Qt::ISODateWithMs).isValid();
            fraction = fraction || time.contains(u'.');
        }
    }
    if (whole && fitsInt)
        return sqlite ? u"INTEGER"_s : (mysql ? u"int"_s : u"integer"_s);
    if (whole && fitsBigint)
        return sqlite ? u"INTEGER"_s : u"bigint"_s;
    if (decimal) {
        if (sqlite)
            return u"NUMERIC"_s;
        if (!mysql)
            return u"numeric"_s;
        // MySQL's DECIMAL alone is DECIMAL(10, 0): the precision the values need.
        const qsizetype s = qMin<qsizetype>(scale, 30);
        return u"decimal(%1,%2)"_s.arg(qMin<qsizetype>(digits + s, 65)).arg(s);
    }
    if (boolean)
        return sqlite ? u"BOOLEAN"_s : u"boolean"_s;
    if (date)
        return sqlite ? u"DATE"_s : u"date"_s;
    if (timestamp) {
        if (sqlite)
            return u"DATETIME"_s;
        return mysql ? (fraction ? u"datetime(6)"_s : u"datetime"_s) : u"timestamp"_s;
    }
    return text(longest);
}

QVariantList CsvImport::inferColumns(const QVariantList &rows) const
{
    const QString driver = driverId();
    const QString nullText = m_options.value(u"nullText"_s).toString();
    const bool emptyIsNull = m_options.value(u"emptyIsNull"_s, true).toBool();
    QVariantList out;
    QSet<QString> taken;
    for (int i = 0; i < m_csvColumns.size(); ++i) {
        QString name = identifier(m_csvColumns.at(i), u"column_%1"_s.arg(i + 1));
        for (int n = 2; taken.contains(name); ++n)
            name = identifier(m_csvColumns.at(i), u"column_%1"_s.arg(i + 1)) + u"_%1"_s.arg(n);
        taken.insert(name);
        QStringList values;
        for (const QVariant &row : rows) {
            const QStringList fields = row.toStringList();
            if (i >= fields.size())
                continue;
            const QString &v = fields.at(i);
            if ((emptyIsNull && v.isEmpty()) || (!nullText.isEmpty() && v == nullText))
                continue;
            values << v;
        }
        out << QVariantMap{
            {u"name"_s, name}, {u"type"_s, inferType(driver, values)}, {u"source"_s, i}};
    }
    return out;
}

QString CsvImport::tableNameFromFile() const
{
    return identifier(QFileInfo(m_file).completeBaseName(), u"imported"_s);
}

Result<DdlPlan> CsvImport::plan() const
{
    const Session *s = session();
    if (!s || !s->driver()) {
        DbError e;
        e.message = tr("Not connected.");
        return tl::unexpected(e);
    }
    const ObjectPath path = ObjectPath::fromVariant(m_table);
    TableDef def;
    def.kind = kind::Table;
    def.schema = path.find(kind::Schema);
    if (def.schema.isEmpty())
        def.schema = path.find(kind::Database);
    def.name = path.isRoot() ? QString() : path.last().name.trimmed();
    for (const Column &c : targetColumns()) {
        ColumnDef col;
        col.name = c.name;
        col.type = c.type;
        col.nullable = c.name != m_primaryKey;
        def.columns << col;
    }
    if (!m_primaryKey.isEmpty())
        def.primaryKey = {m_primaryKey};
    TableChange change;
    change.after = def;
    change.origins.fill(QString(), def.columns.size());
    return s->driver()->dialect().tableChanges(change);
}

QVariantMap CsvImport::createPlan() const
{
    const Result<DdlPlan> p = plan();
    if (!p)
        return {{u"sql"_s, QString()}, {u"error"_s, p.error().message}};
    QStringList steps;
    for (const DdlStep &step : p->steps)
        steps << step.sql + u';';
    return {{u"sql"_s, steps.join(u"\n"_s)}, {u"error"_s, QString()}};
}

QStringList CsvImport::typeChoices() const
{
    Session *s = session();
    const ObjectPath path = ObjectPath::fromVariant(m_table);
    CatalogCache *cache = s ? s->catalogFor(path.find(kind::Database)) : nullptr;
    const std::optional<EditChoices> choices
        = cache ? cache->editChoices(choicesPathOf(path)) : std::nullopt;
    return choices ? choices->types : QStringList{};
}

void CsvImport::loadTypes()
{
    Session *s = session();
    const ObjectPath path = choicesPathOf(ObjectPath::fromVariant(m_table));
    CatalogCache *cache = s ? s->catalogFor(path.find(kind::Database)) : nullptr;
    if (!cache || path.isRoot())
        return;
    if (cache->editChoices(path)) {
        emit typeChoicesChanged();
        return;
    }
    QObject::disconnect(m_typesLoaded);
    m_typesLoaded = connect(cache, &CatalogCache::loaded, this,
                            [this, path](CatalogCache::What what, const ObjectPath &loaded) {
                                if (what == CatalogCache::What::EditChoices && loaded == path) {
                                    QObject::disconnect(m_typesLoaded);
                                    emit typeChoicesChanged();
                                }
                            });
    cache->loadEditChoices(path);
}

int CsvImport::rowsPerStatement(const QString &driverId, int columns)
{
    // Bound parameters per statement: SQLite's SQLITE_MAX_VARIABLE_NUMBER (since 3.32), the
    // PostgreSQL and MySQL protocols' 16-bit count.
    const int limit = driverId == u"sqlite"_s ? 32766 : 65535;
    return std::clamp(limit / qMax(1, columns), 1, MaxRowsPerStatement);
}

void CsvImport::start()
{
    if (isRunning())
        return;
    ++m_generation;
    m_rows = 0;
    m_line = 0;
    m_error.clear();
    m_errorLine = 0;
    m_finalElapsed = 0;
    m_state = State::Running;
    m_timer.start();
    emit progressChanged();

    Session *s = session();
    if (!s || s->state() != Session::State::Connected || !s->driver()) {
        finish(State::Failed, tr("Not connected."));
        return;
    }
    if (m_table.isEmpty()) {
        finish(State::Failed, tr("No table to import into."));
        return;
    }
    if (m_file.isEmpty()) {
        finish(State::Failed, tr("Choose a file to import."));
        return;
    }
    if (const CsvFormat f = format(); !CsvReader(nullptr, f).isValid()) {
        finish(State::Failed, tr("Unknown encoding: %1").arg(f.encoding));
        return;
    }
    // A new table: its DDL, checked here; it runs in the task.
    DdlPlan createPlan;
    if (m_createTable) {
        if (const QStringList problems = this->problems(); !problems.isEmpty()) {
            finish(State::Failed, problems.first());
            return;
        }
        Result<DdlPlan> p = plan();
        if (!p) {
            finish(State::Failed, p.error().message);
            return;
        }
        createPlan = std::move(*p);
    }
    const bool creating = m_createTable;
    const bool multiple = s->driver()->capabilities().has(Capability::MultipleDatabases);
    m_tabId = u"import:%1"_s.arg(++g_imports);
    ConnectionWorker *worker = s->workerForTab(m_tabId, multiple ? m_database : QString());
    if (!worker) {
        finish(State::Failed, tr("Not connected."));
        return;
    }
    m_worker = worker;
    connect(worker, &QObject::destroyed, this, [this] {
        if (isRunning())
            finish(State::Failed, tr("The connection was closed."));
    });

    m_cancel = std::make_shared<std::atomic_bool>(false);
    const std::shared_ptr<std::atomic_bool> cancelled = m_cancel;
    const IDialect &dialect = s->driver()->dialect();
    const QString driverId = s->driver()->id();
    const bool dollar = driverId == u"postgres"_s; // $1, else ?
    const ObjectPath path = ObjectPath::fromVariant(m_table);
    const QString table = dialect.qualifiedName(path);
    const QString begin = dialect.beginTransactionSql();
    const QString deleteSql = m_deleteFirst && !creating ? u"DELETE FROM "_s + table : QString();
    // A new table's columns from newColumns; an existing table's as mapped (read in the task).
    const QVariantMap mapping = [this] {
        if (!m_createTable)
            return m_mapping;
        QVariantMap out;
        for (const Column &c : targetColumns())
            out.insert(c.name, c.source);
        return out;
    }();
    const CsvFormat csv = format();
    const QString nullText = m_options.value(u"nullText"_s).toString();
    const bool emptyIsNull = m_options.value(u"emptyIsNull"_s, true).toBool();
    const QString file = m_file;
    ExecOptions options = s->defaultExecOptions();
    options.readOnly = false;
    const int generation = m_generation;
    QPointer<CsvImport> self(this);
    // Reports to this thread through the worker (it lives here).
    const auto report = [self, worker, generation](const Outcome &o, bool done) {
        QMetaObject::invokeMethod(
            worker,
            [self, generation, o, done] {
                if (!self || self->m_generation != generation || !self->isRunning())
                    return;
                self->m_rows = o.rows;
                self->m_line = o.line;
                if (done)
                    self->finish(o.state, o.error, o.errorLine);
                else
                    emit self->progressChanged();
            },
            Qt::QueuedConnection);
    };
    // The quoted list of names for the dialect, for the task (the dialect is thread-safe).
    const IDialect *dia = &dialect;

    worker->runTask([=](IConnection *c) {
        Outcome o;
        const auto fail = [&](const QString &error, qint64 line = 0) {
            o.state = State::Failed;
            o.error = error;
            o.errorLine = line;
        };
        const auto exec = [&](const QString &sql, const QList<Value> &params,
                              StatementOrigin origin) -> std::optional<DbError> {
            Result<std::unique_ptr<IResultCursor>> r
                = c->execute({.sql = sql, .params = params, .origin = origin}, options);
            if (!r)
                return r.error();
            (*r)->close();
            return std::nullopt;
        };

        // A new table: created inside the transaction where DDL is transactional; otherwise
        // (MySQL) before it, committed, and dropped again if the import fails.
        bool created = false;
        const auto create = [&]() -> bool {
            for (const DdlStep &step : createPlan.steps) {
                if (const auto e = exec(step.sql, {}, StatementOrigin::User)) {
                    fail(e->message);
                    return false;
                }
            }
            created = true;
            return true;
        };
        const bool createFirst = creating && !createPlan.transactional;
        const auto rollback = [&] {
            exec(u"ROLLBACK"_s, {}, StatementOrigin::Internal);
            if (created && createFirst)
                exec(u"DROP TABLE "_s + table, {}, StatementOrigin::User);
        };
        if (createFirst && !create()) {
            report(o, true);
            return;
        }
        if (const auto e = exec(begin, {}, StatementOrigin::Internal)) {
            fail(e->message);
            rollback();
            report(o, true);
            return;
        }
        if (creating && !createFirst && !create()) {
            rollback();
            report(o, true);
            return;
        }

        // The columns written, in the table's order.
        Result<TableDef> def = c->catalog().table(path);
        if (!def) {
            fail(def.error().message);
            rollback();
            report(o, true);
            return;
        }
        QList<Target> targets;
        for (const ColumnDef &col : std::as_const(def->columns)) {
            const int source = mapping.value(col.name, static_cast<int>(Default)).toInt();
            if (source == Default) {
                if (required(col)) {
                    fail(
                        tr("%1 needs a value: it has no default and can't be NULL.").arg(col.name));
                    rollback();
                    report(o, true);
                    return;
                }
                continue;
            }
            Target t;
            t.name = col.name;
            t.info.name = col.name;
            t.info.kind = col.kind;
            t.info.nativeType = col.type;
            t.source = source;
            targets << t;
        }
        if (targets.isEmpty()) {
            fail(tr("No column is imported."));
            rollback();
            report(o, true);
            return;
        }

        QFile in(file);
        if (!in.open(QIODevice::ReadOnly)) {
            fail(tr("Can't read %1: %2").arg(file, in.errorString()));
            rollback();
            report(o, true);
            return;
        }
        CsvReader reader(&in, csv);

        QStringList names;
        for (const Target &t : std::as_const(targets))
            names << dia->quoteIdentifier(t.name);
        const QString head = u"INSERT INTO %1 (%2) VALUES "_s.arg(table, names.join(u", "_s));
        const int perStatement = rowsPerStatement(driverId, static_cast<int>(targets.size()));
        const auto insertSql = [&](qsizetype rows) {
            QStringList tuples;
            int n = 0;
            for (qsizetype r = 0; r < rows; ++r) {
                QStringList marks;
                for (qsizetype i = 0; i < targets.size(); ++i)
                    marks << (dollar ? u"$%1"_s.arg(++n) : u"?"_s);
                tuples << u'(' + marks.join(u", "_s) + u')';
            }
            return head + tuples.join(u", "_s);
        };
        QString fullSql; // for full batches, built once
        if (!deleteSql.isEmpty()) {
            if (const auto e = exec(deleteSql, {}, StatementOrigin::User)) {
                rollback();
                fail(e->message);
                report(o, true);
                return;
            }
        }

        QList<Value> params;
        QList<qint64> lines; // of the batch's rows
        const QString savepoint = u"owl_import"_s;
        // Writes the batch; false (and `o` failed) when it can't.
        const auto flush = [&]() -> bool {
            if (lines.isEmpty())
                return true;
            const qsizetype rows = lines.size();
            if (rows == perStatement && fullSql.isEmpty())
                fullSql = insertSql(rows);
            const QString sql = rows == perStatement ? fullSql : insertSql(rows);
            if (const auto e = exec(u"SAVEPOINT "_s + savepoint, {}, StatementOrigin::Internal)) {
                fail(e->message);
                return false;
            }
            if (const auto e = exec(sql, params, StatementOrigin::Internal)) {
                // Which row: each on its own, until one fails.
                exec(u"ROLLBACK TO SAVEPOINT "_s + savepoint, {}, StatementOrigin::Internal);
                const QString one = insertSql(1);
                const qsizetype width = targets.size();
                for (qsizetype r = 0; r < rows; ++r) {
                    if (const auto rowError
                        = exec(one, params.mid(r * width, width), StatementOrigin::Internal)) {
                        fail(tr("Line %1: %2").arg(lines.at(r)).arg(rowError->message),
                             lines.at(r));
                        return false;
                    }
                }
                fail(e->message, lines.first());
                return false;
            }
            if (const auto e
                = exec(u"RELEASE SAVEPOINT "_s + savepoint, {}, StatementOrigin::Internal)) {
                fail(e->message);
                return false;
            }
            o.rows += rows;
            params.clear();
            lines.clear();
            report(o, false);
            return true;
        };

        QStringList fields;
        bool headerSkipped = !csv.header;
        bool ok = true;
        while (ok && reader.next(fields)) {
            o.line = reader.line();
            if (fields.size() == 1 && fields.first().isEmpty())
                continue; // an empty line
            if (!headerSkipped) {
                headerSkipped = true;
                continue;
            }
            for (const Target &t : std::as_const(targets)) {
                if (t.source == Null) {
                    params << Value::null();
                    continue;
                }
                if (t.source >= fields.size()) {
                    fail(tr("Line %1 has %n field(s); %2 is read from field %3.", "",
                            static_cast<int>(fields.size()))
                             .arg(reader.line())
                             .arg(t.name)
                             .arg(t.source + 1),
                         reader.line());
                    ok = false;
                    break;
                }
                const QString &text = fields.at(t.source);
                if ((emptyIsNull && text.isEmpty()) || (!nullText.isEmpty() && text == nullText))
                    params << Value::null();
                else
                    params << convert(t.info, text);
            }
            if (!ok)
                break;
            lines << reader.line();
            if (lines.size() >= perStatement) {
                if (cancelled->load()) {
                    o.state = State::Cancelled;
                    ok = false;
                    break;
                }
                ok = flush();
            }
        }
        if (ok && !reader.error().isEmpty()) {
            fail(reader.error(), reader.line());
            ok = false;
        }
        if (ok && cancelled->load()) {
            o.state = State::Cancelled;
            ok = false;
        }
        if (ok)
            ok = flush();
        if (ok) {
            if (const auto e = exec(u"COMMIT"_s, {}, StatementOrigin::Internal)) {
                fail(e->message);
                rollback();
            }
        } else {
            rollback();
        }
        if (o.state != State::Finished)
            o.rows = 0; // rolled back: nothing kept
        report(o, true);
    });
}

void CsvImport::cancel()
{
    if (!isRunning())
        return;
    if (m_cancel)
        m_cancel->store(true);
}

void CsvImport::finish(State state, const QString &error, qint64 errorLine)
{
    ++m_generation;
    m_cancel.reset();
    m_error = error;
    m_errorLine = errorLine;
    release();
    m_state = state;
    m_finalElapsed = m_timer.isValid() ? m_timer.elapsed() : 0;
    // A new table: the tree lists it (or, dropped again, not).
    if (m_createTable && state != State::Idle) {
        const ObjectPath path = ObjectPath::fromVariant(m_table);
        Session *s = session();
        if (CatalogCache *cache = s ? s->catalogFor(path.find(kind::Database)) : nullptr;
            cache && path.depth() > 1)
            cache->invalidate(path.parent());
    }
    emit progressChanged();
    if (state == State::Finished)
        emit finished();
}

void CsvImport::release()
{
    if (m_worker)
        m_worker->disconnect(this);
    m_worker = nullptr;
    if (!m_tabId.isEmpty()) {
        if (Session *s = session())
            s->releaseTab(m_tabId);
        m_tabId.clear();
    }
}

} // namespace owl::app
