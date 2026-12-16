// SPDX-License-Identifier: GPL-3.0-or-later
#include "sqlcompleter.h"

#include "appcontext.h"
#include "completionsource.h"
#include "editorcontroller.h"
#include "session.h"
#include "sessionmanager.h"
#include "settings.h"

#include <QTextCursor>
#include <QTextDocument>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

QString kindName(CompletionItem::Kind kind)
{
    switch (kind) {
    case CompletionItem::Kind::Keyword:
        return u"keyword"_s;
    case CompletionItem::Kind::Schema:
        return u"schema"_s;
    case CompletionItem::Kind::Table:
        return u"table"_s;
    case CompletionItem::Kind::View:
        return u"view"_s;
    case CompletionItem::Kind::MaterializedView:
        return u"matview"_s;
    case CompletionItem::Kind::Column:
        return u"column"_s;
    case CompletionItem::Kind::Function:
        return u"function"_s;
    case CompletionItem::Kind::Join:
        return u"join"_s;
    }
    return {};
}

QString iconOf(CompletionItem::Kind kind)
{
    switch (kind) {
    case CompletionItem::Kind::Keyword:
        return u"code"_s;
    case CompletionItem::Kind::Schema:
        return u"schema"_s;
    case CompletionItem::Kind::Table:
        return u"table"_s;
    case CompletionItem::Kind::View:
        return u"eye"_s;
    case CompletionItem::Kind::MaterializedView:
        return u"table-shortcut"_s;
    case CompletionItem::Kind::Column:
        return u"table-column"_s;
    case CompletionItem::Kind::Function:
        return u"math-function"_s;
    case CompletionItem::Kind::Join:
        return u"link"_s;
    }
    return {};
}

bool isIdentifierChar(QChar c)
{
    return c.isLetterOrNumber() || c == u'_' || c == u'$';
}

constexpr int maxItems = 200; // the popup scrolls; more than this is noise
constexpr qsizetype maxRecent = 50;

// Items accepted lately, per session (sql-editor.md §4.3): in memory, shared by its editors.
QHash<QString, QStringList> &recentPicks()
{
    static QHash<QString, QStringList> picks;
    return picks;
}

} // namespace

SqlCompleter::SqlCompleter(EditorController *editor)
    : QAbstractListModel(editor)
    , m_editor(editor)
{
    m_refreshTimer.setSingleShot(true);
    m_refreshTimer.setInterval(0);
    connect(&m_refreshTimer, &QTimer::timeout, this, &SqlCompleter::refresh);
    m_triggerTimer.setSingleShot(true);
    m_triggerTimer.setInterval(0);
    connect(&m_triggerTimer, &QTimer::timeout, this, &SqlCompleter::autoTrigger);
}

SqlCompleter::~SqlCompleter() = default;

int SqlCompleter::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_items.size());
}

QVariant SqlCompleter::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_items.size())
        return {};
    const CompletionItem &item = m_items.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
    case LabelRole:
        return item.label;
    case DetailRole:
        return item.detail;
    case KindRole:
        return kindName(item.kind);
    case IconRole:
        return iconOf(item.kind);
    case SignatureRole:
        return item.signature;
    case DescriptionRole:
        return item.description;
    case MatchesRole: {
        QVariantList out;
        for (const int p : item.matches)
            out << p;
        return out;
    }
    default:
        return {};
    }
}

QHash<int, QByteArray> SqlCompleter::roleNames() const
{
    return {{LabelRole, "label"},
            {DetailRole, "detail"},
            {KindRole, "kind"},
            {IconRole, "iconName"},
            {MatchesRole, "matches"},
            {SignatureRole, "signature"},
            {DescriptionRole, "description"}};
}

bool SqlCompleter::hasDetails() const
{
    return std::ranges::any_of(m_items, [](const CompletionItem &i) {
        return !i.signature.isEmpty() || !i.description.isEmpty();
    });
}

void SqlCompleter::setSession(const QString &sessionId, const QString &database)
{
    if (sessionId == m_sessionId && database == m_database)
        return;
    m_sessionId = sessionId;
    m_database = database;
    m_catalogSource.reset();
}

void SqlCompleter::setSessionManager(SessionManager *sessions)
{
    m_sessions = sessions;
}

void SqlCompleter::setSource(CompletionSource *source)
{
    m_testSource = source;
}

KeywordCase SqlCompleter::keywordCase() const
{
    if (m_keywordCase)
        return *m_keywordCase;
    AppContext *context = AppContext::currentIfAny();
    const QString value = context && context->settings()
        ? context->settings()->value(u"editor.keywordCase"_s).toString()
        : QString();
    if (value == u"upper")
        return KeywordCase::Upper;
    if (value == u"lower")
        return KeywordCase::Lower;
    return KeywordCase::AsTyped;
}

bool SqlCompleter::autoComplete() const
{
    if (m_autoComplete)
        return *m_autoComplete;
    AppContext *context = AppContext::currentIfAny();
    return !context || !context->settings()
        || context->settings()->value(u"editor.autoComplete"_s).toBool();
}

// The session's catalog for the editor's database while it is connected; a new one when the
// session reconnected (its caches are new).
const CompletionSource *SqlCompleter::source()
{
    if (m_testSource)
        return m_testSource;
    AppContext *context = AppContext::currentIfAny();
    SessionManager *sessions = m_sessions ? m_sessions.get()
        : context                         ? context->sessionManager()
                                          : nullptr;
    Session *session
        = sessions && !m_sessionId.isEmpty() ? sessions->session(m_sessionId) : nullptr;
    CatalogCache *cache = session && session->state() == Session::State::Connected
        ? session->catalogFor(m_database)
        : nullptr;
    if (!cache) {
        m_catalogSource.reset();
        return nullptr;
    }
    if (!m_catalogSource || m_catalogSource->cache() != cache) {
        m_catalogSource = std::make_unique<CatalogCompletionSource>(cache, m_database);
        if (m_watched)
            disconnect(m_watched, nullptr, this, nullptr);
        m_watched = cache;
        connect(cache, &CatalogCache::loaded, this, &SqlCompleter::catalogLoaded);
        connect(cache, &CatalogCache::loadFailed, this,
                [this](CatalogCache::What what, const ObjectPath &path) {
                    if (m_catalogSource)
                        m_catalogSource->noteFailed(what, path);
                    catalogLoaded();
                });
        connect(cache, &CatalogCache::invalidated, this, [this] {
            if (m_catalogSource)
                m_catalogSource->forgetFailures();
        });
    }
    return m_catalogSource.get();
}

void SqlCompleter::catalogLoaded()
{
    if (m_active)
        m_refreshTimer.start();
}

std::optional<CompletionResult> SqlCompleter::run(qsizetype *statementStart)
{
    QTextDocument *document = m_editor->document();
    if (!document)
        return std::nullopt;
    const int cursor = m_editor->cursorPosition();
    const QString text = document->toPlainText();
    const StatementSpan span = m_editor->statementAround(text, cursor);
    *statementStart = span.start;
    const QString statement = text.mid(span.start, span.length);
    const CompletionSource *names = source();
    CompletionResult result = owl::complete({.statement = statement,
                                             .cursor = cursor - span.start,
                                             .dialect = m_editor->dialect(),
                                             .source = names,
                                             .keywordCase = keywordCase(),
                                             .recent = recentPicks().value(m_sessionId)});
    if (m_catalogSource && names == m_catalogSource.get() && !result.missing.isEmpty())
        m_catalogSource->load(result.missing);
    return result;
}

void SqlCompleter::show(const CompletionResult &result, qsizetype statementStart)
{
    beginResetModel();
    m_items = result.items.mid(0, maxItems);
    endResetModel();
    const int start = int(statementStart + result.replaceStart);
    if (start != m_start) {
        m_start = start;
        emit positionChanged();
    }
    m_end = int(statementStart + result.replaceEnd);
    emit countChanged();
    setActive(true);
}

void SqlCompleter::setActive(bool active)
{
    if (active == m_active)
        return;
    m_active = active;
    emit activeChanged();
}

void SqlCompleter::complete()
{
    qsizetype statementStart = 0;
    const std::optional<CompletionResult> result = run(&statementStart);
    if (!result || result->context == CompletionResult::Context::None) {
        close();
        return;
    }
    m_explicit = true;
    show(*result, statementStart);
}

void SqlCompleter::close()
{
    m_refreshTimer.stop();
    m_triggerTimer.stop();
    m_explicit = false;
    setActive(false);
    if (!m_items.isEmpty()) {
        beginResetModel();
        m_items.clear();
        endResetModel();
        emit countChanged();
    }
}

void SqlCompleter::refresh()
{
    if (!m_active)
        return;
    qsizetype statementStart = 0;
    const std::optional<CompletionResult> result = run(&statementStart);
    const bool keywordsOnly = result && result->context == CompletionResult::Context::Keyword;
    if (!result || result->context == CompletionResult::Context::None
        || (keywordsOnly && !m_explicit)
        || (result->items.isEmpty() && result->missing.isEmpty())) {
        close();
        return;
    }
    show(*result, statementStart);
}

// After a character typed at the cursor: "." or the second character of a word opens the popup
// where an object or column is expected (decision 093).
void SqlCompleter::autoTrigger()
{
    QTextDocument *document = m_editor->document();
    const int cursor = m_editor->cursorPosition();
    if (m_active || !document || m_typedAt < 0 || cursor != m_typedAt + 1 || !autoComplete())
        return;
    const QChar typed = document->characterAt(m_typedAt);
    if (typed != u'.') {
        if (!isIdentifierChar(typed))
            return;
        int start = m_typedAt;
        while (start > 0 && isIdentifierChar(document->characterAt(start - 1)))
            --start;
        if (cursor - start < 2)
            return;
    }
    qsizetype statementStart = 0;
    const std::optional<CompletionResult> result = run(&statementStart);
    if (!result)
        return;
    using Context = CompletionResult::Context;
    const bool names = result->context == Context::ObjectName
        || result->context == Context::QualifiedMember || result->context == Context::ColumnName
        || result->context == Context::JoinCondition;
    if (!names || (result->items.isEmpty() && result->missing.isEmpty()))
        return;
    m_explicit = false;
    show(*result, statementStart);
}

void SqlCompleter::contentsChange(int position, int removed, int added)
{
    if (m_accepting || (removed == 0 && added == 0))
        return;
    if (m_active) {
        m_refreshTimer.start(); // once the cursor has moved with the edit
        return;
    }
    m_typedAt = removed == 0 && added == 1 ? position : -1;
    if (m_typedAt >= 0)
        m_triggerTimer.start();
}

void SqlCompleter::cursorMoved()
{
    if (!m_active || m_refreshTimer.isActive())
        return; // an edit's refresh decides
    const int cursor = m_editor->cursorPosition();
    if (cursor < m_start || cursor > m_end)
        close();
}

int SqlCompleter::accept(int row)
{
    QTextDocument *document = m_editor->document();
    if (!m_active || !document || row < 0 || row >= m_items.size()) {
        close();
        return -1;
    }
    // Typed since the last refresh: complete again, and take the same item from the new list.
    const CompletionItem chosen = m_items.at(row);
    if (m_refreshTimer.isActive()) {
        m_refreshTimer.stop();
        refresh();
        if (!m_active)
            return -1;
    }
    const auto same = std::ranges::find_if(m_items, [&chosen](const CompletionItem &i) {
        return i.kind == chosen.kind && i.label == chosen.label
            && i.insertText == chosen.insertText;
    });
    const CompletionItem item = same != m_items.cend() ? *same : chosen;
    const int last = document->characterCount() - 1;
    QTextCursor cursor(document);
    cursor.setPosition(qBound(0, m_start, last));
    cursor.setPosition(qBound(0, m_end, last), QTextCursor::KeepAnchor);
    m_accepting = true;
    cursor.insertText(item.insertText);
    m_accepting = false;
    remember(item);
    close();
    if (item.cursor >= 0 && item.cursor <= item.insertText.size())
        return int(cursor.position() - item.insertText.size() + item.cursor);
    return cursor.position();
}

void SqlCompleter::remember(const CompletionItem &item)
{
    QStringList &picks = recentPicks()[m_sessionId];
    const QString key = completionKey(item);
    picks.removeAll(key);
    picks.prepend(key);
    if (picks.size() > maxRecent)
        picks.resize(maxRecent);
}

} // namespace owl::app
