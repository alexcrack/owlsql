// SPDX-License-Identifier: GPL-3.0-or-later
#include "palettemodel.h"

#include "appcontext.h"
#include "commandregistry.h"
#include "historystore.h"
#include "owl/core/fuzzymatch.h"
#include "sessionmanager.h"
#include "snippetstore.h"

#include <QDate>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <optional>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr int MinScorePerCharacter = 3;
constexpr int CategoryPenalty = 4;
constexpr qsizetype MaxSqlLine = 200;

int typedLength(const QString &text)
{
    return static_cast<int>(std::ranges::count_if(text, [](QChar c) { return !c.isSpace(); }));
}

// Letters scattered across the words aren't a match worth showing: at least MinScorePerCharacter
// on average (a single letter only at a word start).
bool goodEnough(const FuzzyMatch &match, const QString &text)
{
    return match.score >= MinScorePerCharacter * typedLength(text);
}

// Commands the palette never lists: opening it again from itself.
bool hidden(const QString &id)
{
    return id == u"palette.open";
}

QString objectKey(const QString &sessionId, const ObjectPath &path)
{
    return u"object:"_s + sessionId + u'/' + path.toString();
}

// A recent object, stored as JSON (see PaletteModel::recent).
std::optional<ObjectSearch::Hit> recentObject(const QString &entry)
{
    if (!entry.startsWith(u'{'))
        return std::nullopt;
    const QJsonObject o = QJsonDocument::fromJson(entry.toUtf8()).object();
    const ObjectPath path = ObjectPath::fromVariant(o.value(u"path"_s).toArray().toVariantList());
    if (path.isRoot() || o.value(u"session"_s).toString().isEmpty())
        return std::nullopt;
    return ObjectSearch::Hit{.sessionId = o.value(u"session"_s).toString(),
                             .sessionName = o.value(u"sessionName"_s).toString(),
                             .object = {.path = path, .icon = o.value(u"icon"_s).toString()}};
}

QString recentEntry(const QString &sessionId, const QString &sessionName, const ObjectPath &path,
                    const QString &icon)
{
    const QJsonObject o{{u"session"_s, sessionId},
                        {u"sessionName"_s, sessionName},
                        {u"path"_s, QJsonArray::fromVariantList(path.toVariant())},
                        {u"icon"_s, icon}};
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QString recentKey(const QString &entry)
{
    if (const auto object = recentObject(entry))
        return objectKey(object->sessionId, object->object.path);
    return entry;
}

// A statement on one line, cut short.
QString sqlLine(const QString &sql)
{
    QString line = sql.simplified();
    if (line.size() > MaxSqlLine)
        line = line.left(MaxSqlLine - 1) + u'…';
    return line;
}

// Where the typed words occur in `line` (case ignored): highlights for a history row.
QList<int> wordPositions(const QString &text, const QString &line)
{
    QList<int> out;
    for (const QString &word : text.split(u' ', Qt::SkipEmptyParts)) {
        for (qsizetype at = line.indexOf(word, 0, Qt::CaseInsensitive); at >= 0;
             at = line.indexOf(word, at + word.size(), Qt::CaseInsensitive)) {
            for (qsizetype i = at; i < at + word.size(); ++i)
                out.append(static_cast<int>(i));
        }
    }
    std::ranges::sort(out);
    const auto [first, last] = std::ranges::unique(out);
    out.erase(first, last);
    return out;
}

} // namespace

PaletteModel::PaletteModel(QObject *parent)
    : QAbstractListModel(parent)
{
    m_searchDelay.setSingleShot(true);
    m_searchDelay.setInterval(SearchDelayMs);
    connect(&m_searchDelay, &QTimer::timeout, this, [this] {
        if (m_objects)
            m_objects->start(m_query.trimmed().mid(mode() == u"objects" ? 1 : 0).trimmed());
        updateBusy();
    });
    setRegistry(CommandRegistry::instance());
}

void PaletteModel::classBegin()
{
    // Created by QML: the application's sessions and history.
    AppContext *context = AppContext::current();
    setSessions(context->sessionManager());
    setObjectSearch(new ObjectSearch(context->sessionManager(), this));
    setHistory(context->historyStore());
    setSnippets(context->snippets());
}

void PaletteModel::setRegistry(CommandRegistry *registry)
{
    if (m_registry)
        disconnect(m_registry, nullptr, this, nullptr);
    m_registry = registry;
    if (m_registry) {
        connect(m_registry, &CommandRegistry::changed, this, &PaletteModel::rebuild);
        connect(m_registry, &CommandRegistry::enabledChanged, this, &PaletteModel::rebuild);
    }
    rebuild();
}

void PaletteModel::setObjectSearch(ObjectSearch *search)
{
    if (m_objects)
        disconnect(m_objects, nullptr, this, nullptr);
    m_objects = search;
    if (m_objects) {
        connect(m_objects, &ObjectSearch::changed, this, [this] {
            updateBusy();
            rebuild();
        });
    }
    rebuild();
}

void PaletteModel::setHistory(HistoryStore *history)
{
    if (m_history)
        disconnect(m_history, nullptr, this, nullptr);
    m_history = history;
    if (m_history) {
        connect(m_history, &HistoryStore::changed, this, [this] {
            if (mode() == u"history" || m_query.trimmed().isEmpty())
                rebuild();
        });
    }
    rebuild();
}

void PaletteModel::setSnippets(SnippetStore *snippets)
{
    if (m_snippets)
        disconnect(m_snippets, nullptr, this, nullptr);
    m_snippets = snippets;
    if (m_snippets)
        connect(m_snippets, &SnippetStore::changed, this, &PaletteModel::rebuild);
    rebuild();
}

void PaletteModel::setDriverId(const QString &driverId)
{
    if (driverId == m_driverId)
        return;
    m_driverId = driverId;
    emit driverIdChanged();
    rebuild();
}

void PaletteModel::setSessions(SessionManager *sessions)
{
    m_sessions = sessions;
    rebuild();
}

void PaletteModel::setQuery(const QString &query)
{
    if (query == m_query)
        return;
    m_query = query;
    emit queryChanged();
    searchObjects();
    rebuild();
}

void PaletteModel::setRecent(const QStringList &recent)
{
    if (recent == m_recent)
        return;
    m_recent = recent.mid(0, MaxRecent);
    m_recentKeys.clear();
    for (const QString &entry : std::as_const(m_recent))
        m_recentKeys << recentKey(entry);
    emit recentChanged();
    rebuild();
}

QString PaletteModel::mode() const
{
    const QString text = m_query.trimmed();
    if (text.startsWith(u'>'))
        return u"actions"_s;
    if (text.startsWith(u'@'))
        return u"objects"_s;
    if (text.startsWith(u'#'))
        return u"history"_s;
    if (text.startsWith(u'!'))
        return u"snippets"_s;
    return u"all"_s;
}

bool PaletteModel::isBusy() const
{
    return m_busy;
}

void PaletteModel::updateBusy()
{
    const bool busy = m_searchDelay.isActive() || (m_objects && m_objects->isBusy());
    if (busy == m_busy)
        return;
    m_busy = busy;
    emit busyChanged();
    emit emptyTextChanged();
}

QString PaletteModel::emptyText() const
{
    const QString m = mode();
    const QString text = m_query.trimmed().mid(m == u"all" ? 0 : 1).trimmed();
    if (m_busy && (m == u"objects" || m == u"all") && !text.isEmpty())
        return tr("Searching…");
    if (m == u"actions")
        return tr("No matching actions");
    if (m == u"objects") {
        if (!m_objects || !m_objects->hasSessions())
            return tr("Connect to a session to find its tables and views.");
        return text.isEmpty() ? tr("Type a table or view name.")
                              : tr("No matching tables or views");
    }
    if (m == u"snippets") {
        if (!m_snippets || m_snippets->snippetsFor(m_driverId).isEmpty())
            return tr("No snippets yet. Save one from a query tab: Snippets → Save as Snippet.");
        return tr("No matching snippets");
    }
    if (m == u"history") {
        if (!m_history || !m_history->isOpen())
            return tr("History is not available.");
        return text.isEmpty() ? tr("No statements yet.") : tr("No matching statements");
    }
    return text.isEmpty() ? tr("Type to find an action or a table. > actions, @ objects, "
                               "# history, ! snippets.")
                          : tr("Nothing matches");
}

void PaletteModel::searchObjects()
{
    const QString m = mode();
    const QString text = m_query.trimmed().mid(m == u"all" ? 0 : 1).trimmed();
    if ((m == u"objects" || m == u"all") && !text.isEmpty() && m_objects) {
        m_searchDelay.start();
    } else {
        m_searchDelay.stop();
        if (m_objects && !m_objects->text().isEmpty())
            m_objects->start({});
    }
    updateBusy();
}

int PaletteModel::recentBoost(const QString &key) const
{
    const qsizetype at = m_recentKeys.indexOf(key);
    return at < 0 ? 0 : static_cast<int>(MaxRecent - at);
}

bool PaletteModel::sessionExists(const QString &sessionId) const
{
    return !m_sessions || !m_sessions->info(sessionId).isEmpty();
}

QString PaletteModel::sessionName(const QString &sessionId, const QString &fallback) const
{
    QString name = m_sessions ? m_sessions->info(sessionId).value(u"name"_s).toString() : QString();
    return name.isEmpty() ? fallback : name;
}

QList<PaletteModel::Row> PaletteModel::actionRows(const QString &text) const
{
    QList<Row> rows;
    if (!m_registry)
        return rows;
    const bool listing = text.isEmpty(); // ">" alone: every action
    for (const CommandRegistry::Command &command : m_registry->commands()) {
        if (hidden(command.id) || !m_registry->isEnabled(command.id))
            continue;
        const QString title = m_registry->title(command.id);
        // The category counts too ("grid ins" finds Grid · Insert Row), title first.
        std::optional<FuzzyMatch> match = fuzzyMatch(text, title);
        if (!match) {
            const QString full = command.category + u' ' + title;
            if (const auto both = fuzzyMatch(text, full)) {
                match = FuzzyMatch{.score = both->score - CategoryPenalty, .positions = {}};
                const qsizetype offset = command.category.size() + 1;
                for (const int p : both->positions) {
                    if (p >= offset)
                        match->positions.append(static_cast<int>(p - offset));
                }
            }
        }
        if (!match || !goodEnough(*match, text))
            continue;
        rows.append({.kind = u"action"_s,
                     .key = command.id,
                     .title = title,
                     .detail = command.category,
                     .shortcut = m_registry->shortcutText(command.id),
                     .icon = u"command"_s,
                     .matches = match->positions,
                     .section = tr("Actions"),
                     .score = match->score + recentBoost(command.id),
                     .sessionId = {},
                     .sessionName = {},
                     .path = {},
                     .sql = {}});
    }
    // Best match first; for ">" alone (all scores 0 but recent boosts) by category and title;
    // between equal matches the shorter title, being the closer one.
    std::ranges::stable_sort(rows, [listing](const Row &a, const Row &b) {
        if (a.score != b.score)
            return a.score > b.score;
        if (listing && a.detail != b.detail)
            return a.detail.localeAwareCompare(b.detail) < 0;
        if (!listing && a.title.size() != b.title.size())
            return a.title.size() < b.title.size();
        return a.title.localeAwareCompare(b.title) < 0;
    });
    return rows;
}

PaletteModel::Row PaletteModel::objectRow(const ObjectSearch::Hit &hit) const
{
    const ObjectPath &path = hit.object.path;
    QString location = path.find(kind::Schema);
    if (location.isEmpty())
        location = path.find(kind::Database);
    const QString session = sessionName(hit.sessionId, hit.sessionName);
    return {.kind = u"object"_s,
            .key = objectKey(hit.sessionId, path),
            .title = path.last().name,
            .detail = location.isEmpty() ? session : location + u" · "_s + session,
            .shortcut = {},
            .icon = hit.object.icon,
            .matches = {},
            .section = tr("Objects"),
            .score = 0,
            .sessionId = hit.sessionId,
            .sessionName = session,
            .path = path,
            .sql = {}};
}

QList<PaletteModel::Row> PaletteModel::objectRows(const QString &text) const
{
    QList<Row> rows;
    if (!m_objects || text.isEmpty())
        return rows;
    QSet<QString> seen;
    for (const ObjectSearch::Hit &hit : m_objects->hits()) {
        if (hit.object.path.isRoot())
            continue;
        // Hits of an earlier text stay until the new ones arrive: matched against this one.
        const std::optional<FuzzyMatch> match = fuzzyMatch(text, hit.object.path.last().name);
        if (!match || !goodEnough(*match, text))
            continue;
        Row row = objectRow(hit);
        if (seen.contains(row.key))
            continue;
        seen.insert(row.key);
        row.matches = match->positions;
        row.score = match->score + recentBoost(row.key);
        rows.append(std::move(row));
    }
    std::ranges::stable_sort(rows, [](const Row &a, const Row &b) {
        if (a.score != b.score)
            return a.score > b.score;
        if (a.title.size() != b.title.size())
            return a.title.size() < b.title.size();
        if (a.title != b.title)
            return a.title.localeAwareCompare(b.title) < 0;
        return a.detail.localeAwareCompare(b.detail) < 0;
    });
    if (rows.size() > MaxObjects)
        rows.resize(MaxObjects);
    return rows;
}

QList<PaletteModel::Row> PaletteModel::historyRows(const QString &text, int limit) const
{
    QList<Row> rows;
    if (!m_history || !m_history->isOpen())
        return rows;
    const QList<HistoryStore::Entry> entries
        = m_history->search({.text = text, .sessionId = {}, .errorsOnly = false, .limit = limit});
    for (const HistoryStore::Entry &e : entries) {
        const QString line = sqlLine(e.sql);
        const QString when = e.at.date() == QDate::currentDate()
            ? e.at.toString(u"HH:mm"_s)
            : e.at.toString(u"yyyy-MM-dd HH:mm"_s);
        const QString session = sessionName(e.sessionId, e.sessionName);
        rows.append({.kind = u"history"_s,
                     .key = u"history:"_s + QString::number(e.id),
                     .title = line,
                     .detail = session.isEmpty() ? when : session + u" · "_s + when,
                     .shortcut = {},
                     .icon = e.status == u"error" ? u"alert-circle"_s : u"history"_s,
                     .matches = wordPositions(text, line),
                     .section = tr("History"),
                     .score = 0,
                     .sessionId = e.sessionId,
                     .sessionName = session,
                     .path = {},
                     .sql = e.sql});
    }
    return rows;
}

QList<PaletteModel::Row> PaletteModel::snippetRows(const QString &text) const
{
    QList<Row> rows;
    if (!m_snippets)
        return rows;
    for (const SnippetStore::Snippet &s : m_snippets->snippetsFor(m_driverId)) {
        // The name, fuzzily; else the words of the body (a lower score).
        FuzzyMatch match{.score = 0, .positions = {}};
        if (!text.isEmpty()) {
            if (const auto byName = fuzzyMatch(text, s.name); byName && goodEnough(*byName, text)) {
                match = *byName;
            } else {
                const QStringList words = text.split(u' ', Qt::SkipEmptyParts);
                const bool inBody = std::ranges::all_of(words, [&s](const QString &w) {
                    return s.body.contains(w, Qt::CaseInsensitive);
                });
                if (!inBody)
                    continue;
                match.score = MinScorePerCharacter * typedLength(text);
            }
        }
        rows.append({.kind = u"snippet"_s,
                     .key = u"snippet:"_s + s.id,
                     .title = s.name,
                     .detail = sqlLine(s.body),
                     .shortcut = {},
                     .icon = u"code"_s,
                     .matches = match.positions,
                     .section = tr("Snippets"),
                     .score = match.score,
                     .sessionId = {},
                     .sessionName = {},
                     .path = {},
                     .sql = s.body});
    }
    // Best match first, then by name (the store's order).
    std::ranges::stable_sort(rows, [](const Row &a, const Row &b) { return a.score > b.score; });
    return rows;
}

QList<PaletteModel::Row> PaletteModel::recentRows(bool actions, bool objects) const
{
    QList<Row> rows;
    for (const QString &entry : m_recent) {
        if (const auto object = recentObject(entry)) {
            if (!objects || !sessionExists(object->sessionId))
                continue;
            Row row = objectRow(*object);
            row.section = tr("Recent");
            rows.append(std::move(row));
            continue;
        }
        if (!actions || !m_registry || !m_registry->contains(entry) || hidden(entry)
            || !m_registry->isEnabled(entry))
            continue;
        rows.append({.kind = u"action"_s,
                     .key = entry,
                     .title = m_registry->title(entry),
                     .detail = {},
                     .shortcut = m_registry->shortcutText(entry),
                     .icon = u"command"_s,
                     .matches = {},
                     .section = tr("Recent"),
                     .score = 0,
                     .sessionId = {},
                     .sessionName = {},
                     .path = {},
                     .sql = {}});
    }
    return rows;
}

void PaletteModel::rebuild()
{
    const QString m = mode();
    const QString text = m_query.trimmed().mid(m == u"all" ? 0 : 1).trimmed();
    QList<Row> rows;
    if (m == u"actions") {
        rows = actionRows(text);
    } else if (m == u"objects") {
        rows = text.isEmpty() ? recentRows(false, true) : objectRows(text);
    } else if (m == u"history") {
        rows = historyRows(text, MaxHistory);
    } else if (m == u"snippets") {
        rows = snippetRows(text);
    } else if (text.isEmpty()) {
        rows = recentRows(true, true) + historyRows({}, RecentHistory);
    } else {
        // The sections by their best match (actions, objects, snippets on a tie).
        QList<QList<Row>> sections{actionRows(text), objectRows(text), snippetRows(text)};
        std::ranges::stable_sort(sections, [](const QList<Row> &a, const QList<Row> &b) {
            const int sa = a.isEmpty() ? -1 : a.first().score;
            const int sb = b.isEmpty() ? -1 : b.first().score;
            return sa > sb;
        });
        for (QList<Row> &section : sections)
            rows += std::move(section);
    }

    const bool countChanges = rows.size() != m_rows.size();
    beginResetModel();
    m_rows = std::move(rows);
    endResetModel();
    if (countChanges)
        emit countChanged();
    emit emptyTextChanged();
}

void PaletteModel::pushRecent(const QString &entry, const QString &key)
{
    QStringList recent{entry};
    for (qsizetype i = 0; i < m_recent.size(); ++i) {
        if (m_recentKeys.at(i) != key)
            recent << m_recent.at(i);
    }
    setRecent(recent);
}

void PaletteModel::activate(int row, bool alternate)
{
    if (row < 0 || row >= m_rows.size())
        return;
    // A copy: pushRecent() rebuilds the rows.
    const Row picked = m_rows.at(row); // NOLINT(performance-unnecessary-copy-initialization)
    if (picked.kind == u"action") {
        if (!m_registry)
            return;
        pushRecent(picked.key, picked.key);
        m_registry->trigger(picked.key);
    } else if (picked.kind == u"object") {
        pushRecent(recentEntry(picked.sessionId, picked.sessionName, picked.path, picked.icon),
                   picked.key);
        emit objectChosen(picked.sessionId, picked.path.toVariant(), picked.title, picked.icon,
                          alternate);
    } else if (picked.kind == u"history") {
        emit historyChosen(picked.sessionId, picked.sql);
    } else if (picked.kind == u"snippet") {
        emit snippetChosen(picked.sql);
    }
}

int PaletteModel::rowOf(const QString &key) const
{
    for (qsizetype i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i).key == key)
            return static_cast<int>(i);
    }
    return -1;
}

int PaletteModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : count();
}

QVariant PaletteModel::data(const QModelIndex &index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid))
        return {};
    const Row &row = m_rows.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
    case TitleRole:
        return row.title;
    case KindRole:
        return row.kind;
    case KeyRole:
        return row.key;
    case DetailRole:
        return row.detail;
    case ShortcutRole:
        return row.shortcut;
    case IconRole:
        return row.icon;
    case MatchesRole: {
        QVariantList out;
        out.reserve(row.matches.size());
        for (const int p : row.matches)
            out.append(p);
        return out;
    }
    case SectionRole:
        return row.section;
    default:
        return {};
    }
}

QHash<int, QByteArray> PaletteModel::roleNames() const
{
    return {{KindRole, "kind"},       {KeyRole, "key"},           {TitleRole, "title"},
            {DetailRole, "detail"},   {ShortcutRole, "shortcut"}, {IconRole, "iconName"},
            {MatchesRole, "matches"}, {SectionRole, "section"}};
}

} // namespace owl::app
