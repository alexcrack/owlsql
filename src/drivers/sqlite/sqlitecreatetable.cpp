// SPDX-License-Identifier: GPL-3.0-or-later
#include "sqlitecreatetable.h"

#include <array>

namespace owl::sqlite {

namespace {

struct Token
{
    enum class Kind : quint8 { Word, Quoted, String, Number, Punct };
    Kind kind;
    QString text; // a quoted identifier without its quotes
    qsizetype start;
    qsizetype end; // one past
};

// Identifiers ("x", `x`, [x], bare), strings, numbers and punctuation; comments are skipped.
std::optional<QList<Token>> tokenize(const QString &sql)
{
    QList<Token> out;
    const qsizetype n = sql.size();
    qsizetype i = 0;
    while (i < n) {
        const QChar c = sql.at(i);
        if (c.isSpace()) {
            ++i;
        } else if (c == u'-' && i + 1 < n && sql.at(i + 1) == u'-') {
            while (i < n && sql.at(i) != u'\n')
                ++i;
        } else if (c == u'/' && i + 1 < n && sql.at(i + 1) == u'*') {
            const qsizetype close = sql.indexOf(u"*/", i + 2);
            if (close < 0)
                return std::nullopt;
            i = close + 2;
        } else if (c == u'"' || c == u'`' || c == u'\'' || c == u'[') {
            const QChar closing = c == u'[' ? QChar(u']') : c;
            QString text;
            qsizetype j = i + 1;
            for (;; ++j) {
                if (j >= n)
                    return std::nullopt;
                if (sql.at(j) == closing) {
                    if (closing != u']' && j + 1 < n && sql.at(j + 1) == closing) {
                        text += closing; // doubled quote
                        ++j;
                        continue;
                    }
                    break;
                }
                text += sql.at(j);
            }
            out.append({.kind = c == u'\'' ? Token::Kind::String : Token::Kind::Quoted,
                        .text = text,
                        .start = i,
                        .end = j + 1});
            i = j + 1;
        } else if (c.isLetter() || c == u'_') {
            qsizetype j = i;
            while (j < n
                   && (sql.at(j).isLetterOrNumber() || sql.at(j) == u'_' || sql.at(j) == u'$'))
                ++j;
            out.append(
                {.kind = Token::Kind::Word, .text = sql.mid(i, j - i), .start = i, .end = j});
            i = j;
        } else if (c.isDigit() || (c == u'.' && i + 1 < n && sql.at(i + 1).isDigit())) {
            qsizetype j = i;
            while (j < n && (sql.at(j).isLetterOrNumber() || sql.at(j) == u'.'))
                ++j;
            out.append(
                {.kind = Token::Kind::Number, .text = sql.mid(i, j - i), .start = i, .end = j});
            i = j;
        } else {
            out.append({.kind = Token::Kind::Punct, .text = QString(c), .start = i, .end = i + 1});
            ++i;
        }
    }
    return out;
}

bool isWord(const Token &t, QLatin1StringView word)
{
    return t.kind == Token::Kind::Word && t.text.compare(word, Qt::CaseInsensitive) == 0;
}

bool isPunct(const Token &t, QChar c)
{
    return t.kind == Token::Kind::Punct && t.text.at(0) == c;
}

// The index of the ")" that closes the "(" at `open`, or -1.
qsizetype closingParen(const QList<Token> &tokens, qsizetype open)
{
    int depth = 0;
    for (qsizetype i = open; i < tokens.size(); ++i) {
        if (isPunct(tokens.at(i), u'('))
            ++depth;
        else if (isPunct(tokens.at(i), u')') && --depth == 0)
            return i;
    }
    return -1;
}

// Words that end a column's type and start its constraints.
bool startsConstraint(const Token &t)
{
    static constexpr std::array words{
        QLatin1StringView("CONSTRAINT"), QLatin1StringView("PRIMARY"),
        QLatin1StringView("NOT"),        QLatin1StringView("NULL"),
        QLatin1StringView("UNIQUE"),     QLatin1StringView("CHECK"),
        QLatin1StringView("DEFAULT"),    QLatin1StringView("COLLATE"),
        QLatin1StringView("REFERENCES"), QLatin1StringView("GENERATED"),
        QLatin1StringView("AS")};
    return std::ranges::any_of(words, [&](QLatin1StringView w) { return isWord(t, w); });
}

} // namespace

std::optional<CreateTableInfo> parseCreateTable(const QString &sql)
{
    const std::optional<QList<Token>> lexed = tokenize(sql);
    if (!lexed)
        return std::nullopt;
    const QList<Token> &tokens = *lexed;
    if (tokens.isEmpty() || !isWord(tokens.first(), QLatin1StringView("CREATE")))
        return std::nullopt;
    // The column list: the first "(" (the table name comes before it; AS SELECT has none).
    qsizetype open = 0;
    while (open < tokens.size() && !isPunct(tokens.at(open), u'('))
        ++open;
    const qsizetype close = open < tokens.size() ? closingParen(tokens, open) : -1;
    if (close < 0)
        return std::nullopt;
    const auto textBetween = [&](qsizetype from, qsizetype to) { // tokens [from, to)
        return from < to
            ? sql.mid(tokens.at(from).start, tokens.at(to - 1).end - tokens.at(from).start)
                  .trimmed()
            : QString();
    };

    CreateTableInfo out;
    // Each top-level part between commas.
    qsizetype partStart = open + 1;
    for (qsizetype i = open + 1; i <= close; ++i) {
        if (isPunct(tokens.at(i), u'(')) {
            i = closingParen(tokens, i);
            if (i < 0)
                return std::nullopt;
            continue;
        }
        if (!isPunct(tokens.at(i), u',') && i != close)
            continue;
        const qsizetype partEnd = i;
        if (partStart >= partEnd)
            return std::nullopt;
        const Token &first = tokens.at(partStart);
        const bool tableConstraint = isWord(first, QLatin1StringView("CONSTRAINT"))
            || isWord(first, QLatin1StringView("PRIMARY"))
            || isWord(first, QLatin1StringView("UNIQUE"))
            || isWord(first, QLatin1StringView("CHECK"))
            || isWord(first, QLatin1StringView("FOREIGN"));
        qsizetype k = partStart;
        CreateTableInfo::Column column;
        if (!tableConstraint) {
            if (first.kind != Token::Kind::Word && first.kind != Token::Kind::Quoted)
                return std::nullopt;
            column.name = first.text;
            k = partStart + 1;
            while (k < partEnd && !startsConstraint(tokens.at(k))) { // the type
                if (isPunct(tokens.at(k), u'(')) {
                    k = closingParen(tokens, k);
                    if (k < 0)
                        return std::nullopt;
                }
                ++k;
            }
        }
        // Constraints (a table constraint is one of them, without a column).
        QString name;
        while (k < partEnd) {
            const Token &t = tokens.at(k);
            if (isWord(t, QLatin1StringView("CONSTRAINT")) && k + 1 < partEnd) {
                name = tokens.at(k + 1).text;
                k += 2;
                continue;
            }
            if (isWord(t, QLatin1StringView("CHECK")) && k + 1 < partEnd
                && isPunct(tokens.at(k + 1), u'(')) {
                const qsizetype end = closingParen(tokens, k + 1);
                if (end < 0 || end >= partEnd)
                    return std::nullopt;
                out.checks.append({.name = name, .expression = textBetween(k + 2, end)});
                name.clear();
                k = end + 1;
                continue;
            }
            if (isWord(t, QLatin1StringView("COLLATE")) && k + 1 < partEnd && !tableConstraint) {
                column.collation = tokens.at(k + 1).text;
                k += 2;
                continue;
            }
            if (isWord(t, QLatin1StringView("AUTOINCREMENT"))) {
                column.autoincrement = true;
                ++k;
                continue;
            }
            if (isWord(t, QLatin1StringView("AS")) && k + 1 < partEnd
                && isPunct(tokens.at(k + 1), u'(') && !tableConstraint) {
                const qsizetype end = closingParen(tokens, k + 1);
                if (end < 0 || end >= partEnd)
                    return std::nullopt;
                column.generatedExpr = textBetween(k + 2, end);
                column.generatedStored
                    = end + 1 < partEnd && isWord(tokens.at(end + 1), QLatin1StringView("STORED"));
                k = end + 1;
                continue;
            }
            if (isPunct(t, u'(')) {
                k = closingParen(tokens, k);
                if (k < 0)
                    return std::nullopt;
            }
            if (!isWord(t, QLatin1StringView("CONSTRAINT")))
                name.clear(); // a name belongs to the constraint right after it
            ++k;
        }
        if (!tableConstraint)
            out.columns.append(column);
        partStart = i + 1;
    }
    return out;
}

std::optional<CreateViewInfo> parseCreateView(const QString &sql)
{
    const std::optional<QList<Token>> lexed = tokenize(sql);
    if (!lexed)
        return std::nullopt;
    const QList<Token> &tokens = *lexed;
    // CREATE [TEMP | TEMPORARY] VIEW [IF NOT EXISTS] [schema .] name [(columns)] AS query
    qsizetype i = 0;
    const auto word = [&](QLatin1StringView w) {
        if (i < tokens.size() && isWord(tokens.at(i), w)) {
            ++i;
            return true;
        }
        return false;
    };
    if (!word(QLatin1StringView("CREATE")))
        return std::nullopt;
    if (!word(QLatin1StringView("TEMP")))
        word(QLatin1StringView("TEMPORARY"));
    if (!word(QLatin1StringView("VIEW")))
        return std::nullopt;
    if (word(QLatin1StringView("IF"))
        && !(word(QLatin1StringView("NOT")) && word(QLatin1StringView("EXISTS"))))
        return std::nullopt;
    const auto isName = [&](qsizetype at) {
        return at < tokens.size()
            && (tokens.at(at).kind == Token::Kind::Word || tokens.at(at).kind == Token::Kind::Quoted
                || tokens.at(at).kind == Token::Kind::String);
    };
    if (!isName(i))
        return std::nullopt;
    ++i;
    if (i < tokens.size() && isPunct(tokens.at(i), u'.')) {
        if (!isName(i + 1))
            return std::nullopt;
        i += 2;
    }
    CreateViewInfo out;
    if (i < tokens.size() && isPunct(tokens.at(i), u'(')) {
        const qsizetype close = closingParen(tokens, i);
        if (close < 0)
            return std::nullopt;
        for (qsizetype j = i + 1; j < close; ++j) {
            if (isPunct(tokens.at(j), u','))
                continue;
            if (!isName(j))
                return std::nullopt;
            out.columnNames << tokens.at(j).text;
        }
        i = close + 1;
    }
    if (!word(QLatin1StringView("AS")) || i >= tokens.size())
        return std::nullopt;
    out.query = sql.mid(tokens.at(i).start).trimmed();
    while (out.query.endsWith(u';'))
        out.query = out.query.chopped(1).trimmed();
    return out;
}

std::optional<CreateTriggerInfo> parseCreateTrigger(const QString &sql)
{
    const std::optional<QList<Token>> lexed = tokenize(sql);
    if (!lexed)
        return std::nullopt;
    const QList<Token> &tokens = *lexed;
    // CREATE [TEMP | TEMPORARY] TRIGGER [IF NOT EXISTS] [schema .] name
    // [BEFORE | AFTER | INSTEAD OF] DELETE | INSERT | UPDATE [OF columns] ON table
    // [FOR EACH ROW] [WHEN expression] BEGIN statements END
    qsizetype i = 0;
    const auto word = [&](QLatin1StringView w) {
        if (i < tokens.size() && isWord(tokens.at(i), w)) {
            ++i;
            return true;
        }
        return false;
    };
    const auto isName = [&](qsizetype at) {
        return at < tokens.size()
            && (tokens.at(at).kind == Token::Kind::Word || tokens.at(at).kind == Token::Kind::Quoted
                || tokens.at(at).kind == Token::Kind::String);
    };
    // [schema .] name: the name.
    const auto name = [&]() -> std::optional<QString> {
        if (!isName(i))
            return std::nullopt;
        QString out = tokens.at(i).text;
        ++i;
        if (i < tokens.size() && isPunct(tokens.at(i), u'.')) {
            if (!isName(i + 1))
                return std::nullopt;
            out = tokens.at(i + 1).text;
            i += 2;
        }
        return out;
    };
    if (!word(QLatin1StringView("CREATE")))
        return std::nullopt;
    if (!word(QLatin1StringView("TEMP")))
        word(QLatin1StringView("TEMPORARY"));
    if (!word(QLatin1StringView("TRIGGER")))
        return std::nullopt;
    if (word(QLatin1StringView("IF"))
        && !(word(QLatin1StringView("NOT")) && word(QLatin1StringView("EXISTS"))))
        return std::nullopt;
    CreateTriggerInfo out;
    const std::optional<QString> triggerName = name();
    if (!triggerName)
        return std::nullopt;
    out.name = *triggerName;
    // No timing is BEFORE.
    out.timing = QStringLiteral("BEFORE");
    if (word(QLatin1StringView("AFTER")))
        out.timing = QStringLiteral("AFTER");
    else if (word(QLatin1StringView("INSTEAD")))
        out.timing = word(QLatin1StringView("OF")) ? QStringLiteral("INSTEAD OF") : QString();
    else
        word(QLatin1StringView("BEFORE"));
    if (out.timing.isEmpty())
        return std::nullopt;
    for (const QLatin1StringView event :
         {QLatin1StringView("DELETE"), QLatin1StringView("INSERT"), QLatin1StringView("UPDATE")}) {
        if (word(event)) {
            out.event = event;
            break;
        }
    }
    if (out.event.isEmpty())
        return std::nullopt;
    if (out.event == u"UPDATE" && word(QLatin1StringView("OF"))) {
        while (isName(i)) {
            out.updateColumns << tokens.at(i).text;
            ++i;
            if (i >= tokens.size() || !isPunct(tokens.at(i), u','))
                break;
            ++i;
        }
        if (out.updateColumns.isEmpty())
            return std::nullopt;
    }
    if (!word(QLatin1StringView("ON")))
        return std::nullopt;
    const std::optional<QString> table = name();
    if (!table)
        return std::nullopt;
    out.table = *table;
    if (word(QLatin1StringView("FOR"))
        && !(word(QLatin1StringView("EACH")) && word(QLatin1StringView("ROW"))))
        return std::nullopt;
    // WHEN runs up to the BEGIN outside parentheses; the body from there to the last END.
    qsizetype begin = -1;
    const qsizetype whenAt
        = i < tokens.size() && isWord(tokens.at(i), QLatin1StringView("WHEN")) ? i : -1;
    int depth = 0;
    for (qsizetype j = i; j < tokens.size(); ++j) {
        if (isPunct(tokens.at(j), u'('))
            ++depth;
        else if (isPunct(tokens.at(j), u')'))
            --depth;
        else if (depth == 0 && isWord(tokens.at(j), QLatin1StringView("BEGIN"))) {
            begin = j;
            break;
        }
    }
    if (begin < 0 || (whenAt < 0 && begin != i) || begin == whenAt + 1)
        return std::nullopt;
    if (whenAt >= 0)
        out.when = sql.mid(tokens.at(whenAt).end, tokens.at(begin).start - tokens.at(whenAt).end)
                       .trimmed();
    qsizetype end = tokens.size() - 1;
    while (end > begin && isPunct(tokens.at(end), u';'))
        --end;
    if (end <= begin || !isWord(tokens.at(end), QLatin1StringView("END")))
        return std::nullopt;
    out.body = sql.mid(tokens.at(begin).end, tokens.at(end).start - tokens.at(begin).end).trimmed();
    return out;
}

} // namespace owl::sqlite
