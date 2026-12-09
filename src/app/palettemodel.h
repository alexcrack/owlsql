// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractListModel>
#include <QPointer>
#include <QStringList>
#include <QtQmlIntegration/qqmlintegration.h>

namespace owl::app {

class CommandRegistry;

// The command palette's results (decision 220): for `query`, the commands that can run now,
// fuzzy-matched on their titles and ranked; with nothing typed, the recent picks. A leading ">"
// asks for actions only (objects "@" and history "#" come with their sources).
//   PaletteModel { query: field.text; recent: UiState.value("palette.recent", []) }
//   model.activate(row) runs it; `recent` then has it first.
class PaletteModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged FINAL)
    // Command ids, most recent first (kept by the caller, e.g. in UiState).
    Q_PROPERTY(QStringList recent READ recent WRITE setRecent NOTIFY recentChanged FINAL)
    Q_PROPERTY(int count READ count NOTIFY countChanged FINAL)

public:
    enum Role : quint16 {
        KindRole = Qt::UserRole + 1, // "action"
        KeyRole, // the command id
        TitleRole,
        DetailRole, // the category
        ShortcutRole, // native text, "" if none
        IconRole,
        MatchesRole, // positions in the title that matched (for highlighting)
        SectionRole, // "Recent" / "Actions"
    };
    Q_ENUM(Role)

    static constexpr int MaxRecent = 12;

    explicit PaletteModel(QObject *parent = nullptr);

    // The commands come from this registry (CommandRegistry::instance() by default).
    void setRegistry(CommandRegistry *registry);

    QString query() const { return m_query; }
    void setQuery(const QString &query);
    QStringList recent() const { return m_recent; }
    void setRecent(const QStringList &recent);
    int count() const { return static_cast<int>(m_rows.size()); }

    // Runs the row's command and moves it to the front of `recent`.
    Q_INVOKABLE void activate(int row);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

signals:
    void queryChanged();
    void recentChanged();
    void countChanged();

private:
    struct Row
    {
        QString id;
        QString title;
        QString detail;
        QString shortcut;
        QList<int> matches;
        QString section;
        int score = 0;
    };

    void rebuild();

    QPointer<CommandRegistry> m_registry;
    QString m_query;
    QStringList m_recent;
    QList<Row> m_rows;
};

} // namespace owl::app
