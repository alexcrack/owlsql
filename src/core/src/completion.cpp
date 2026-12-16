// SPDX-License-Identifier: GPL-3.0-or-later
#include "owl/core/completion.h"

#include "owl/core/catalog.h"
#include "owl/core/dialect.h"
#include "owl/core/fuzzymatch.h"
#include "owl/core/sqltokenizer.h"

#include <QHash>
#include <QSet>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace owl {

namespace {

using Context = CompletionResult::Context;
using Kind = CompletionItem::Kind;

// Score bonuses by what an item is in its context (sql-editor.md §4.3); a prefix match adds
// PrefixBonus, a fuzzy match its own score.
constexpr int PrefixBonus = 1000;
constexpr int CteBonus = 400;
constexpr int ColumnBonus = 500;
constexpr int ObjectBonus = 300;
constexpr int SchemaBonus = 100;
constexpr int KeywordBonus = 0;
constexpr int OuterPenalty = 50; // per query level out from the cursor's

// The clause a token belongs to, as far as completion cares.
enum class Clause : quint8 {
    None,
    Select,
    From,
    Join,
    On,
    Using,
    Where,
    GroupBy,
    Having,
    OrderBy,
    Limit,
    Update,
    Set,
    Insert,
    Into,
    Values,
    Delete,
    Returning,
    With,
    Table, // ALTER / DROP / TRUNCATE TABLE: an existing table follows
    Create, // CREATE TABLE / VIEW / INDEX: a new name follows
    Other, // CREATE, ALTER, UNION…: nothing to complete until the next clause
    InsertColumns, // INSERT INTO t ( … )
};

bool is(QStringView word, QLatin1StringView keyword)
{
    return word.compare(keyword, Qt::CaseInsensitive) == 0;
}

bool isAnyOf(QStringView word, std::initializer_list<QLatin1StringView> keywords)
{
    return std::ranges::any_of(keywords, [word](QLatin1StringView k) { return is(word, k); });
}

// A token with its text; trivia (whitespace, comments) left out.
struct Tok
{
    SqlToken::Type type;
    qsizetype start;
    qsizetype end;
    QStringView text;
    bool unterminated;

    bool isWord(QLatin1StringView keyword) const
    {
        return type == SqlToken::Type::Word && is(text, keyword);
    }
    bool isSymbol(QChar c) const
    {
        return type == SqlToken::Type::Symbol && text.size() == 1 && text.front() == c;
    }
};

// Words that end a table reference: never an alias.
bool endsReference(QStringView word)
{
    return isReservedWord(word)
        || isAnyOf(word,
                   {"RETURNING"_L1, "WINDOW"_L1, "LATERAL"_L1, "ONLY"_L1, "STRAIGHT_JOIN"_L1,
                    "USE"_L1, "FORCE"_L1, "IGNORE"_L1, "INDEXED"_L1, "TABLESAMPLE"_L1, "DO"_L1});
}

bool isName(const Tok &t)
{
    return t.type == SqlToken::Type::QuotedIdentifier
        || (t.type == SqlToken::Type::Word && !isReservedWord(t.text));
}

// The name a token spells: quotes removed (and doubled closing quotes undone).
QString nameOf(const Tok &t)
{
    if (t.type != SqlToken::Type::QuotedIdentifier || t.text.size() < 1)
        return t.text.toString();
    const QChar open = t.text.front();
    const QChar close = open == u'[' ? u']' : open;
    QStringView inner = t.text.mid(1);
    if (!t.unterminated && inner.endsWith(close))
        inner.chop(1);
    QString out = inner.toString();
    if (close != u']')
        out.replace(QString(2, close), QString(close));
    return out;
}

// A table reference: FROM a.b x, JOIN (subquery) y, UPDATE t…
struct TableRef
{
    QStringList parts; // [schema, name] or [name]; empty for a subquery
    QString alias;
};

struct Frame
{
    int parent = -1;
    int open = -1; // index of its '(' in the token list
    Clause clause = Clause::None; // set by a clause keyword in this frame
    QList<TableRef> refs;
    QStringList ctes; // WITH names declared at this level
};

std::optional<Clause> clauseOf(QStringView word, QStringView previous)
{
    struct Entry
    {
        QLatin1StringView word;
        Clause clause;
    };
    static constexpr std::array<Entry, 24> plain{{
        {.word = "SELECT"_L1, .clause = Clause::Select},
        {.word = "FROM"_L1, .clause = Clause::From},
        {.word = "JOIN"_L1, .clause = Clause::Join},
        {.word = "ON"_L1, .clause = Clause::On},
        {.word = "USING"_L1, .clause = Clause::Using},
        {.word = "WHERE"_L1, .clause = Clause::Where},
        {.word = "GROUP"_L1, .clause = Clause::GroupBy},
        {.word = "HAVING"_L1, .clause = Clause::Having},
        {.word = "ORDER"_L1, .clause = Clause::OrderBy},
        {.word = "LIMIT"_L1, .clause = Clause::Limit},
        {.word = "OFFSET"_L1, .clause = Clause::Limit},
        {.word = "FETCH"_L1, .clause = Clause::Limit},
        {.word = "SET"_L1, .clause = Clause::Set},
        {.word = "INSERT"_L1, .clause = Clause::Insert},
        {.word = "REPLACE"_L1, .clause = Clause::Insert},
        {.word = "INTO"_L1, .clause = Clause::Into},
        {.word = "VALUES"_L1, .clause = Clause::Values},
        {.word = "DELETE"_L1, .clause = Clause::Delete},
        {.word = "RETURNING"_L1, .clause = Clause::Returning},
        {.word = "WITH"_L1, .clause = Clause::With},
        {.word = "UNION"_L1, .clause = Clause::Other},
        {.word = "INTERSECT"_L1, .clause = Clause::Other},
        {.word = "EXCEPT"_L1, .clause = Clause::Other},
        {.word = "WINDOW"_L1, .clause = Clause::Other},
    }};
    if (is(word, "FROM"_L1) && is(previous, "DISTINCT"_L1))
        return std::nullopt; // IS DISTINCT FROM
    if (is(word, "UPDATE"_L1)) // ON DUPLICATE KEY UPDATE / ON CONFLICT … DO UPDATE: assignments
        return isAnyOf(previous, {"KEY"_L1, "DO"_L1}) ? Clause::Set : Clause::Update;
    if (is(word, "TABLE"_L1))
        return is(previous, "CREATE"_L1) || is(previous, "TEMPORARY"_L1) || is(previous, "TEMP"_L1)
            ? Clause::Create
            : Clause::Table;
    if (isAnyOf(word, {"VIEW"_L1, "INDEX"_L1, "SCHEMA"_L1, "DATABASE"_L1}))
        return Clause::Create;
    if (isAnyOf(word, {"CREATE"_L1, "ALTER"_L1, "DROP"_L1, "TRUNCATE"_L1}))
        return Clause::Other;
    for (const Entry &e : plain) {
        if (is(word, e.word))
            return e.clause;
    }
    return std::nullopt;
}

bool takesTables(Clause c)
{
    return c == Clause::From || c == Clause::Join || c == Clause::Update || c == Clause::Into
        || c == Clause::Table;
}

bool takesColumns(Clause c)
{
    return c == Clause::Select || c == Clause::On || c == Clause::Where || c == Clause::GroupBy
        || c == Clause::Having || c == Clause::OrderBy || c == Clause::Set || c == Clause::Returning
        || c == Clause::Using || c == Clause::InsertColumns;
}

// Whether a token ends an operand: after it comes an operator or a keyword, not a column.
bool endsOperand(const Tok &t)
{
    switch (t.type) {
    case SqlToken::Type::Word:
        return !isReservedWord(t.text) || isAnyOf(t.text, {"NULL"_L1, "TRUE"_L1, "FALSE"_L1});
    case SqlToken::Type::QuotedIdentifier:
    case SqlToken::Type::String:
    case SqlToken::Type::DollarString:
    case SqlToken::Type::Number:
    case SqlToken::Type::Placeholder:
    case SqlToken::Type::CloseParen:
        return true;
    case SqlToken::Type::Symbol:
        return t.isSymbol(u'*');
    default:
        return false;
    }
}

QString applyCase(const QString &keyword, const QString &typed, KeywordCase mode)
{
    QString upper = keyword.toUpper();
    switch (mode) {
    case KeywordCase::Upper:
        return upper;
    case KeywordCase::Lower:
        return upper.toLower();
    case KeywordCase::AsTyped:
        break;
    }
    const bool hasLower = std::ranges::any_of(typed, [](QChar c) { return c.isLower(); });
    const bool hasUpper = std::ranges::any_of(typed, [](QChar c) { return c.isUpper(); });
    return hasLower && !hasUpper ? upper.toLower() : upper;
}

// Generic keywords by place (dialects add theirs through IDialect::completionKeywords()).
QList<QLatin1StringView> keywordsAt(QLatin1StringView where)
{
    namespace c = completion;
    if (where == c::Start)
        return {"SELECT"_L1,      "INSERT INTO"_L1,  "UPDATE"_L1,      "DELETE FROM"_L1,
                "WITH"_L1,        "CREATE TABLE"_L1, "CREATE VIEW"_L1, "CREATE INDEX"_L1,
                "ALTER TABLE"_L1, "DROP TABLE"_L1,   "DROP VIEW"_L1,   "DROP INDEX"_L1,
                "EXPLAIN"_L1,     "BEGIN"_L1,        "COMMIT"_L1,      "ROLLBACK"_L1};
    if (where == c::Operand)
        return {"CASE"_L1, "NOT"_L1, "NULL"_L1, "TRUE"_L1, "FALSE"_L1, "EXISTS"_L1, "CAST"_L1};
    if (where == c::Select)
        return {"FROM"_L1, "AS"_L1};
    if (where == c::From)
        return {"WHERE"_L1,      "JOIN"_L1,       "INNER JOIN"_L1, "LEFT JOIN"_L1,
                "RIGHT JOIN"_L1, "CROSS JOIN"_L1, "AS"_L1,         "GROUP BY"_L1,
                "ORDER BY"_L1,   "LIMIT"_L1,      "UNION"_L1,      "UNION ALL"_L1};
    if (where == c::Condition)
        return {"AND"_L1,      "OR"_L1,          "NOT"_L1,  "IN"_L1,
                "IS NULL"_L1,  "IS NOT NULL"_L1, "LIKE"_L1, "BETWEEN"_L1,
                "GROUP BY"_L1, "ORDER BY"_L1,    "LIMIT"_L1};
    if (where == c::GroupBy)
        return {"HAVING"_L1, "ORDER BY"_L1, "LIMIT"_L1};
    if (where == c::OrderBy)
        return {"ASC"_L1, "DESC"_L1, "LIMIT"_L1};
    if (where == c::Limit)
        return {"OFFSET"_L1};
    if (where == c::Update)
        return {"SET"_L1};
    if (where == c::Set || where == c::Delete)
        return {"WHERE"_L1};
    if (where == c::Into)
        return {"VALUES"_L1, "SELECT"_L1, "DEFAULT VALUES"_L1};
    return {};
}

class Completer
{
public:
    explicit Completer(const CompletionRequest &request)
        : m_request(request)
        , m_sql(request.statement)
    { }

    CompletionResult run();

private:
    bool locateWord(); // false: inside a string or comment
    void scan(); // frames, references, the cursor's frame
    void parseReferences(qsizetype from, int frame, bool commas);
    qsizetype matchingParen(qsizetype open) const;
    Clause clauseAt(int frame) const;
    QList<int> visibleFrames() const;

    void keywords(QLatin1StringView where, int bonus = KeywordBonus);
    void keywordList(const QList<QLatin1StringView> &words, int bonus = KeywordBonus);
    void objectsOf(const QString &schema);
    void defaultObjects();
    void columnsInScope();
    bool qualifiedMembers();
    std::optional<CompletionObject> resolve(const TableRef &ref);
    std::optional<QList<CompletionColumn>> columnsOf(const CompletionObject &object);
    void need(CompletionNeed n);
    void add(Kind kind, const QString &label, const QString &insertText, const QString &detail,
             int bonus);
    QString quoted(const QString &name) const;

    const CompletionRequest &m_request;
    QStringView m_sql;
    CompletionResult m_result;
    QList<Tok> m_tokens; // significant ones
    bool m_quotedWord = false; // the cursor is inside "…
    qsizetype m_before = -1; // the last token before the word at the cursor
    QStringList m_qualifier; // "a.b." before the word
    QList<Frame> m_frames;
    int m_cursorFrame = 0;
    QSet<QString> m_seen;
};

bool Completer::locateWord()
{
    const qsizetype cursor = std::clamp<qsizetype>(m_request.cursor, 0, m_sql.size());
    m_result.replaceStart = m_result.replaceEnd = cursor;
    const QList<SqlToken> all = m_request.dialect ? m_request.dialect->tokenize(m_sql)
                                                  : tokenizeSql(m_sql, SqlLexerOptions{});
    for (const SqlToken &t : all) {
        const qsizetype end = t.start + t.length;
        if (t.start >= cursor || cursor > end)
            continue;
        switch (t.type) {
        case SqlToken::Type::Word:
            m_result.replaceStart = t.start;
            m_result.replaceEnd = end;
            m_result.typed = m_sql.mid(t.start, cursor - t.start).toString();
            break;
        case SqlToken::Type::QuotedIdentifier:
            if (cursor < end || t.unterminated) {
                m_quotedWord = true;
                m_result.replaceStart = t.start;
                m_result.replaceEnd = end;
                m_result.typed = m_sql.mid(t.start + 1, cursor - t.start - 1).toString();
            }
            break;
        case SqlToken::Type::String:
        case SqlToken::Type::DollarString:
        case SqlToken::Type::BlockComment:
            if (cursor < end || t.unterminated)
                return false;
            break;
        case SqlToken::Type::LineComment:
        case SqlToken::Type::Number:
        case SqlToken::Type::Placeholder:
            return false;
        default:
            break;
        }
        break;
    }
    for (const SqlToken &t : all) {
        if (!t.isTrivia())
            m_tokens.append({.type = t.type,
                             .start = t.start,
                             .end = t.start + t.length,
                             .text = t.text(m_sql),
                             .unterminated = t.unterminated});
    }
    for (qsizetype i = 0; i < m_tokens.size() && m_tokens.at(i).end <= m_result.replaceStart; ++i)
        m_before = i;
    // "schema.table." / "alias." right before the word.
    while (m_before >= 1 && m_tokens.at(m_before).isSymbol(u'.')
           && isName(m_tokens.at(m_before - 1)) && m_qualifier.size() < 3) {
        m_qualifier.prepend(nameOf(m_tokens.at(m_before - 1)));
        m_before -= 2;
    }
    return true;
}

qsizetype Completer::matchingParen(qsizetype open) const
{
    int depth = 0;
    for (qsizetype i = open; i < m_tokens.size(); ++i) {
        if (m_tokens.at(i).type == SqlToken::Type::OpenParen)
            ++depth;
        else if (m_tokens.at(i).type == SqlToken::Type::CloseParen && --depth == 0)
            return i;
    }
    return m_tokens.size();
}

void Completer::parseReferences(qsizetype from, int frame, bool commas)
{
    qsizetype i = from;
    const auto at = [this](qsizetype j) -> const Tok * {
        return j < m_tokens.size() ? &m_tokens.at(j) : nullptr;
    };
    while (const Tok *t = at(i)) {
        TableRef ref;
        if (t->isWord("ONLY"_L1) || t->isWord("LATERAL"_L1))
            t = at(++i);
        if (!t)
            return;
        if (t->type == SqlToken::Type::OpenParen) {
            i = matchingParen(i) + 1; // a subquery: its columns come later (slice c)
        } else if (isName(*t)) {
            ref.parts << nameOf(*t);
            ++i;
            while (at(i) && at(i)->isSymbol(u'.') && at(i + 1) && isName(*at(i + 1))) {
                ref.parts << nameOf(*at(i + 1));
                i += 2;
            }
        } else {
            return;
        }
        if (at(i) && at(i)->isWord("AS"_L1))
            ++i;
        if (at(i) && isName(*at(i))
            && (at(i)->type == SqlToken::Type::QuotedIdentifier || !endsReference(at(i)->text))
            && at(i)->start != m_result.replaceStart) {
            ref.alias = nameOf(*at(i));
            ++i;
        }
        if (!ref.parts.isEmpty() || !ref.alias.isEmpty())
            m_frames[frame].refs.append(ref);
        if (!commas || !at(i) || !at(i)->isSymbol(u','))
            return;
        ++i;
    }
}

void Completer::scan()
{
    m_frames = {Frame{}};
    int frame = 0;
    bool cursorSeen = false;
    struct Later
    {
        qsizetype token;
        int frame;
        Clause clause;
    };
    QList<Later> later; // FROM / JOIN… after the cursor: their tables are in scope too
    for (qsizetype i = 0; i < m_tokens.size(); ++i) {
        const Tok &t = m_tokens.at(i);
        if (!cursorSeen && t.start >= m_result.replaceStart) {
            m_cursorFrame = frame;
            cursorSeen = true;
        }
        if (t.type == SqlToken::Type::OpenParen) {
            m_frames.append(Frame{
                .parent = frame, .open = int(i), .clause = Clause::None, .refs = {}, .ctes = {}});
            frame = int(m_frames.size()) - 1;
            continue;
        }
        if (t.type == SqlToken::Type::CloseParen) {
            if (m_frames.at(frame).parent >= 0)
                frame = m_frames.at(frame).parent;
            continue;
        }
        if (t.type != SqlToken::Type::Word && t.type != SqlToken::Type::QuotedIdentifier)
            continue;
        // A CTE: WITH name [(columns)] AS (…), name AS (…)
        if (m_frames.at(frame).clause == Clause::With && isName(t) && i + 1 < m_tokens.size()) {
            qsizetype next = i + 1;
            if (m_tokens.at(next).type == SqlToken::Type::OpenParen)
                next = matchingParen(next) + 1;
            if (next < m_tokens.size() && m_tokens.at(next).isWord("AS"_L1)) {
                m_frames[frame].ctes << nameOf(t);
                continue;
            }
        }
        const bool typing
            = t.start == m_result.replaceStart && m_result.replaceEnd > m_result.replaceStart;
        if (t.type != SqlToken::Type::Word || typing)
            continue; // the word being typed is no clause yet
        const QStringView previous = i > 0 ? m_tokens.at(i - 1).text : QStringView();
        const std::optional<Clause> clause = clauseOf(t.text, previous);
        if (!clause)
            continue;
        const bool references = takesTables(*clause)
            || (*clause == Clause::Using && i + 1 < m_tokens.size()
                && m_tokens.at(i + 1).type != SqlToken::Type::OpenParen);
        if (t.start >= m_result.replaceStart) {
            // After the cursor: only its tables count; the cursor's clause stays.
            if (references)
                later.append({.token = i, .frame = frame, .clause = *clause});
            continue;
        }
        m_frames[frame].clause = *clause;
        if (references)
            parseReferences(i + 1, frame, *clause == Clause::From || *clause == Clause::Using);
    }
    if (!cursorSeen)
        m_cursorFrame = frame;
    const QList<int> visible = visibleFrames();
    for (const Later &l : std::as_const(later)) {
        if (visible.contains(l.frame))
            parseReferences(l.token + 1, l.frame,
                            l.clause == Clause::From || l.clause == Clause::Using);
    }
}

// The clause the cursor's frame is in: its own, or what a parenthesis inherits from around it.
Clause Completer::clauseAt(int frame) const
{
    const Frame &f = m_frames.at(frame);
    if (f.clause != Clause::None || f.parent < 0)
        return f.clause;
    const Clause outer = clauseAt(f.parent);
    // INSERT INTO t ( … ): the table's columns.
    if (outer == Clause::Into && f.open > 0 && isName(m_tokens.at(f.open - 1)))
        return Clause::InsertColumns;
    if (outer == Clause::Values || outer == Clause::Create || outer == Clause::With
        || outer == Clause::Other)
        return Clause::None;
    return outer;
}

QList<int> Completer::visibleFrames() const
{
    QList<int> out;
    for (int f = m_cursorFrame; f >= 0; f = m_frames.at(f).parent)
        out << f;
    return out;
}

void Completer::need(CompletionNeed n)
{
    if (!m_result.missing.contains(n))
        m_result.missing.append(std::move(n));
}

QString Completer::quoted(const QString &name) const
{
    const IDialect *d = m_request.dialect;
    if (!d)
        return name;
    return m_quotedWord || d->needsQuoting(name) ? d->quoteIdentifier(name) : name;
}

void Completer::add(Kind kind, const QString &label, const QString &insertText,
                    const QString &detail, int bonus)
{
    const QString key = QString::number(int(kind)) + u'|' + label + u'|' + insertText;
    if (m_seen.contains(key))
        return;
    CompletionItem item{.kind = kind,
                        .label = label,
                        .insertText = insertText,
                        .detail = detail,
                        .score = bonus,
                        .matches = {}};
    if (!m_result.typed.isEmpty()) {
        const std::optional<FuzzyMatch> match = fuzzyMatch(m_result.typed, label);
        if (!match)
            return;
        item.score += match->score;
        item.matches = match->positions;
        if (label.startsWith(m_result.typed, Qt::CaseInsensitive))
            item.score += PrefixBonus;
    }
    m_seen.insert(key);
    m_result.items.append(std::move(item));
}

void Completer::keywordList(const QList<QLatin1StringView> &words, int bonus)
{
    for (const QLatin1StringView w : words) {
        const QString text = applyCase(QString(w), m_result.typed, m_request.keywordCase);
        add(Kind::Keyword, text, text, {}, bonus);
    }
}

void Completer::keywords(QLatin1StringView where, int bonus)
{
    keywordList(keywordsAt(where), bonus);
    if (!m_request.dialect)
        return;
    for (const QString &w : m_request.dialect->completionKeywords(QString(where))) {
        const QString text = applyCase(w, m_result.typed, m_request.keywordCase);
        add(Kind::Keyword, text, text, {}, bonus);
    }
}

std::optional<QList<CompletionColumn>> Completer::columnsOf(const CompletionObject &object)
{
    const CompletionSource *source = m_request.source;
    if (!source)
        return std::nullopt;
    std::optional<QList<CompletionColumn>> columns = source->columns(object);
    if (!columns)
        need({.what = CompletionNeed::What::Columns, .schema = object.schema, .name = object.name});
    return columns;
}

std::optional<CompletionObject> Completer::resolve(const TableRef &ref)
{
    const CompletionSource *source = m_request.source;
    if (!source || ref.parts.isEmpty())
        return std::nullopt;
    const QString name = ref.parts.last();
    const auto findIn = [&](const QString &schema) -> std::optional<CompletionObject> {
        const std::optional<QList<CompletionObject>> objects = source->objects(schema);
        if (!objects) {
            need({.what = CompletionNeed::What::Objects, .schema = schema, .name = {}});
            return std::nullopt;
        }
        for (const CompletionObject &o : *objects) {
            if (o.name.compare(name, Qt::CaseInsensitive) == 0)
                return o;
        }
        return std::nullopt;
    };
    if (ref.parts.size() >= 2)
        return findIn(ref.parts.at(ref.parts.size() - 2));
    // A CTE of this name hides tables (its columns come in slice c).
    for (const int f : visibleFrames()) {
        for (const QString &cte : m_frames.at(f).ctes) {
            if (cte.compare(name, Qt::CaseInsensitive) == 0)
                return std::nullopt;
        }
    }
    const std::optional<QStringList> defaults = source->defaultSchemas();
    if (!defaults) {
        need({.what = CompletionNeed::What::DefaultSchemas, .schema = {}, .name = {}});
        return std::nullopt;
    }
    for (const QString &schema : *defaults) {
        if (std::optional<CompletionObject> found = findIn(schema))
            return found;
    }
    return std::nullopt;
}

Kind kindOf(const CompletionObject &o)
{
    if (o.kind == kind::View)
        return Kind::View;
    if (o.kind == kind::MaterializedView)
        return Kind::MaterializedView;
    return Kind::Table;
}

void Completer::objectsOf(const QString &schema)
{
    const CompletionSource *source = m_request.source;
    if (!source)
        return;
    const std::optional<QList<CompletionObject>> objects = source->objects(schema);
    if (!objects) {
        need({.what = CompletionNeed::What::Objects, .schema = schema, .name = {}});
        return;
    }
    for (const CompletionObject &o : *objects)
        add(kindOf(o), o.name, quoted(o.name), o.schema, ObjectBonus);
}

void Completer::defaultObjects()
{
    const CompletionSource *source = m_request.source;
    for (const int f : visibleFrames()) {
        for (const QString &cte : m_frames.at(f).ctes)
            add(Kind::Table, cte, quoted(cte), u"WITH"_s, CteBonus);
    }
    if (!source)
        return;
    if (const std::optional<QStringList> defaults = source->defaultSchemas()) {
        for (const QString &schema : *defaults)
            objectsOf(schema);
    } else {
        need({.what = CompletionNeed::What::DefaultSchemas, .schema = {}, .name = {}});
    }
    if (const std::optional<QStringList> schemas = source->schemas()) {
        for (const QString &schema : *schemas)
            add(Kind::Schema, schema, quoted(schema), {}, SchemaBonus);
    } else {
        need({.what = CompletionNeed::What::Schemas, .schema = {}, .name = {}});
    }
}

void Completer::columnsInScope()
{
    struct InScope
    {
        QString label; // alias, else the table's name
        QList<CompletionColumn> columns;
        int bonus; // the cursor's own query first, then the ones around it
    };
    QList<InScope> scope;
    const bool insertColumns = clauseAt(m_cursorFrame) == Clause::InsertColumns;
    int level = 0;
    for (const int f : visibleFrames()) {
        // INSERT INTO t (…): only t, the reference of the frame around the parenthesis.
        const int refsFrame = insertColumns && f == m_cursorFrame ? -1 : f;
        if (refsFrame < 0)
            continue;
        for (const TableRef &ref : m_frames.at(refsFrame).refs) {
            if (const std::optional<CompletionObject> object = resolve(ref)) {
                if (const auto columns = columnsOf(*object))
                    scope.append({.label = ref.alias.isEmpty() ? object->name : ref.alias,
                                  .columns = *columns,
                                  .bonus = ColumnBonus - OuterPenalty * level});
            }
        }
        if (!m_frames.at(f).refs.isEmpty())
            ++level;
        if (insertColumns)
            break; // the INSERT's own table only
    }
    QHash<QString, int> counts;
    for (const InScope &s : std::as_const(scope)) {
        for (const CompletionColumn &c : s.columns)
            ++counts[c.name.toLower()];
    }
    for (const InScope &s : std::as_const(scope)) {
        for (const CompletionColumn &c : s.columns) {
            const bool ambiguous = counts.value(c.name.toLower()) > 1;
            const QString insert = ambiguous && !insertColumns
                ? quoted(s.label) + u'.' + quoted(c.name)
                : quoted(c.name);
            const QString detail = scope.size() > 1 ? c.type + u" · "_s + s.label : c.type;
            add(Kind::Column, c.name, insert, detail, s.bonus);
        }
    }
}

// After "x.": columns of the table or alias x (or of schema.table), else the objects of schema x.
bool Completer::qualifiedMembers()
{
    const CompletionSource *source = m_request.source;
    if (!source)
        return false;
    if (m_qualifier.size() >= 2) {
        const TableRef ref{.parts = m_qualifier.mid(m_qualifier.size() - 2), .alias = {}};
        if (const auto object = resolve(ref)) {
            if (const auto columns = columnsOf(*object)) {
                for (const CompletionColumn &c : *columns)
                    add(Kind::Column, c.name, quoted(c.name), c.type, ColumnBonus);
            }
        }
        return true;
    }
    const QString &x = m_qualifier.constFirst();
    const auto columnsOfRef = [&](const TableRef &ref) {
        if (const auto object = resolve(ref)) {
            if (const auto columns = columnsOf(*object)) {
                for (const CompletionColumn &c : *columns)
                    add(Kind::Column, c.name, quoted(c.name), c.type, ColumnBonus);
            }
        }
    };
    for (const int f : visibleFrames()) {
        for (const TableRef &ref : m_frames.at(f).refs) {
            if (ref.alias.compare(x, Qt::CaseInsensitive) == 0) {
                columnsOfRef(ref);
                return true;
            }
        }
    }
    for (const int f : visibleFrames()) {
        for (const TableRef &ref : m_frames.at(f).refs) {
            if (!ref.parts.isEmpty() && ref.parts.last().compare(x, Qt::CaseInsensitive) == 0) {
                columnsOfRef(ref);
                return true;
            }
        }
    }
    // Not in the statement: a schema, or a table of the default schemas.
    const std::optional<QStringList> schemas = source->schemas();
    if (!schemas) {
        need({.what = CompletionNeed::What::Schemas, .schema = {}, .name = {}});
        return true;
    }
    for (const QString &schema : *schemas) {
        if (schema.compare(x, Qt::CaseInsensitive) == 0) {
            objectsOf(schema);
            return true;
        }
    }
    columnsOfRef(TableRef{.parts = {x}, .alias = {}});
    return true;
}

CompletionResult Completer::run()
{
    if (!locateWord())
        return m_result;
    scan();
    const Clause clause = clauseAt(m_cursorFrame);
    const Tok *previous = m_before >= 0 ? &m_tokens.at(m_before) : nullptr;
    const bool statementStart = !previous && m_qualifier.isEmpty();
    const QStringView leading = m_tokens.isEmpty() ? QStringView() : m_tokens.constFirst().text;
    namespace c = completion;

    if (statementStart) {
        m_result.context = Context::Keyword;
        keywords(c::Start);
    } else if (!m_qualifier.isEmpty()) {
        // FROM schema.| lists the schema's objects; elsewhere x. is a table or alias.
        if (takesTables(clause)) {
            m_result.context = Context::ObjectName;
            objectsOf(m_qualifier.constLast());
        } else if (takesColumns(clause) || clause == Clause::None) {
            m_result.context = Context::QualifiedMember;
            qualifiedMembers();
        }
    } else if (previous->isWord("AS"_L1)) {
        // A new alias.
    } else if (takesTables(clause)) {
        const bool afterKeyword = previous->type == SqlToken::Type::Word
            && (clauseOf(previous->text, {}).has_value()
                || isAnyOf(previous->text, {"ONLY"_L1, "LATERAL"_L1, "EXISTS"_L1}));
        const bool tablePlace
            = afterKeyword || (clause == Clause::From && previous->isSymbol(u','));
        if (tablePlace && !previous->isWord("CREATE"_L1)) {
            m_result.context = Context::ObjectName;
            defaultObjects();
        } else if (endsOperand(*previous)) {
            m_result.context = Context::Keyword;
            if (clause == Clause::Update) {
                keywords(c::Update);
            } else if (clause == Clause::Into) {
                keywords(c::Into);
            } else if (clause == Clause::Table) {
                m_result.context = Context::None;
            } else if (is(leading, "DELETE"_L1)) {
                keywords(c::Delete);
            } else {
                keywords(c::From);
                if (clause == Clause::Join)
                    keywordList({"ON"_L1, "USING"_L1});
            }
        }
    } else if (takesColumns(clause)) {
        if (endsOperand(*previous)) {
            m_result.context = Context::Keyword;
            switch (clause) {
            case Clause::Select:
                keywords(c::Select);
                break;
            case Clause::Where:
            case Clause::On:
            case Clause::Having:
                keywords(c::Condition);
                if (clause == Clause::On)
                    keywordList({"WHERE"_L1, "JOIN"_L1, "LEFT JOIN"_L1, "INNER JOIN"_L1});
                break;
            case Clause::GroupBy:
                keywords(c::GroupBy);
                break;
            case Clause::OrderBy:
                keywords(c::OrderBy);
                break;
            case Clause::Set:
                keywords(c::Set);
                break;
            default:
                m_result.context = Context::None;
                break;
            }
        } else {
            m_result.context = Context::ColumnName;
            columnsInScope();
            if (clause != Clause::InsertColumns) {
                keywords(c::Operand);
                if (previous->isWord("SELECT"_L1))
                    keywordList({"DISTINCT"_L1});
            }
        }
    } else if (clause == Clause::Limit && endsOperand(*previous)) {
        m_result.context = Context::Keyword;
        keywords(c::Limit);
    } else if (clause == Clause::Values && previous->type == SqlToken::Type::CloseParen) {
        m_result.context = Context::Keyword;
        keywords(c::Values);
    } else if (clause == Clause::With && previous->type == SqlToken::Type::CloseParen) {
        m_result.context = Context::Keyword;
        keywordList({"SELECT"_L1, "INSERT INTO"_L1, "UPDATE"_L1, "DELETE FROM"_L1});
    }

    std::ranges::sort(m_result.items, [](const CompletionItem &a, const CompletionItem &b) {
        if (a.score != b.score)
            return a.score > b.score;
        if (const int byName = a.label.compare(b.label, Qt::CaseInsensitive); byName != 0)
            return byName < 0;
        return a.label < b.label;
    });
    return m_result;
}

} // namespace

CompletionResult complete(const CompletionRequest &request)
{
    return Completer(request).run();
}

} // namespace owl
