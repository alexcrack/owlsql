// SPDX-License-Identifier: GPL-3.0-or-later
#include "palettemodel.h"

#include "commandregistry.h"
#include "fuzzymatch.h"

#include <algorithm>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr int MinScorePerCharacter = 3;

int typedLength(const QString &text)
{
    return static_cast<int>(std::ranges::count_if(text, [](QChar c) { return !c.isSpace(); }));
}

// Commands the palette never lists: opening it again from itself.
bool hidden(const QString &id)
{
    return id == u"palette.open";
}

} // namespace

PaletteModel::PaletteModel(QObject *parent)
    : QAbstractListModel(parent)
{
    setRegistry(CommandRegistry::instance());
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

void PaletteModel::setQuery(const QString &query)
{
    if (query == m_query)
        return;
    m_query = query;
    emit queryChanged();
    rebuild();
}

void PaletteModel::setRecent(const QStringList &recent)
{
    if (recent == m_recent)
        return;
    m_recent = recent.mid(0, MaxRecent);
    emit recentChanged();
    rebuild();
}

void PaletteModel::rebuild()
{
    QList<Row> rows;
    if (m_registry) {
        QString text = m_query.trimmed();
        if (text.startsWith(u'>'))
            text = text.mid(1).trimmed();
        if (text.isEmpty()) {
            // Nothing typed: the recent picks that can run now, most recent first.
            for (const QString &id : std::as_const(m_recent)) {
                if (!m_registry->contains(id) || hidden(id) || !m_registry->isEnabled(id))
                    continue;
                rows.append({.id = id,
                             .title = m_registry->title(id),
                             .detail = {},
                             .shortcut = m_registry->shortcutText(id),
                             .matches = {},
                             .section = tr("Recent"),
                             .score = 0});
            }
            if (!m_query.trimmed().isEmpty()) // ">" alone: every action, by category and title
                rows.clear();
        }
        if (!text.isEmpty() || m_query.trimmed() == u">") {
            for (const CommandRegistry::Command &command : m_registry->commands()) {
                if (hidden(command.id) || !m_registry->isEnabled(command.id))
                    continue;
                const QString title = m_registry->title(command.id);
                // The category counts too ("grid ins" finds Grid · Insert Row), title first.
                std::optional<FuzzyMatch> match = fuzzyMatch(text, title);
                if (!match) {
                    const QString full = command.category + u' ' + title;
                    if (const auto both = fuzzyMatch(text, full)) {
                        match = FuzzyMatch{.score = both->score - 4, .positions = {}};
                        const qsizetype offset = command.category.size() + 1;
                        for (const int p : both->positions) {
                            if (p >= offset)
                                match->positions.append(static_cast<int>(p - offset));
                        }
                    }
                }
                // Letters scattered across the words aren't a match worth showing: at least
                // MinScorePerCharacter on average (a single letter only at a word start).
                if (!match || match->score < MinScorePerCharacter * typedLength(text))
                    continue;
                const qsizetype recentAt = m_recent.indexOf(command.id);
                const int boost = recentAt < 0 ? 0 : static_cast<int>(MaxRecent - recentAt);
                rows.append({.id = command.id,
                             .title = title,
                             .detail = command.category,
                             .shortcut = m_registry->shortcutText(command.id),
                             .matches = match->positions,
                             .section = tr("Actions"),
                             .score = match->score + boost});
            }
            // Best match first; for ">" alone (all scores 0 but recent boosts) by category and
            // title; between equal matches the shorter title, being the closer one.
            const bool listing = text.isEmpty();
            std::ranges::stable_sort(rows, [listing](const Row &a, const Row &b) {
                if (a.score != b.score)
                    return a.score > b.score;
                if (listing && a.detail != b.detail)
                    return a.detail.localeAwareCompare(b.detail) < 0;
                if (!listing && a.title.size() != b.title.size())
                    return a.title.size() < b.title.size();
                return a.title.localeAwareCompare(b.title) < 0;
            });
        }
    }
    const bool countChanges = rows.size() != m_rows.size();
    beginResetModel();
    m_rows = std::move(rows);
    endResetModel();
    if (countChanges)
        emit countChanged();
}

void PaletteModel::activate(int row)
{
    if (row < 0 || row >= m_rows.size() || !m_registry)
        return;
    // A copy: setRecent() rebuilds the rows.
    const QString id = m_rows.at(row).id; // NOLINT(performance-unnecessary-copy-initialization)
    QStringList recent = m_recent;
    recent.removeAll(id);
    recent.prepend(id);
    setRecent(recent);
    m_registry->trigger(id);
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
        return u"action"_s;
    case KeyRole:
        return row.id;
    case DetailRole:
        return row.detail;
    case ShortcutRole:
        return row.shortcut;
    case IconRole:
        return u"command"_s;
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
