// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "objectsearch.h"

#include <QAbstractListModel>
#include <QPointer>
#include <QQmlParserStatus>
#include <QStringList>
#include <QTimer>
#include <QtQmlIntegration/qqmlintegration.h>

namespace owl::app {

class CommandRegistry;
class HistoryStore;
class SessionManager;
class SnippetStore;

// The command palette's results (decisions 220, 221). The first character picks the source:
//   ">" actions — the commands that can run now, fuzzy-matched on their titles;
//   "@" objects — tables and views of the connected sessions (ObjectSearch);
//   "#" history — statements run before (HistoryStore's full-text search), newest first;
//   "!" snippets — saved SQL (SnippetStore) for `driverId`'s engine, by name (decision 224);
//   anything else — actions, objects and snippets, the better-matching section first.
// With nothing typed: the recent picks (actions and objects) and the last few statements.
//   PaletteModel { query: field.text; recent: UiState.value("palette.recent", []) }
//   model.activate(row) runs a command, or asks to open an object (objectChosen) or a statement
//   (historyChosen), or to insert a snippet (snippetChosen); actions and objects become the
//   first recent pick.
class PaletteModel
    : public QAbstractListModel
    , public QQmlParserStatus
{
    Q_OBJECT
    QML_ELEMENT
    Q_INTERFACES(QQmlParserStatus)

    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged FINAL)
    // Recent picks, most recent first (kept by the caller, e.g. in UiState): command ids, and
    // objects as JSON ({"session", "name", "path", "icon"}).
    Q_PROPERTY(QStringList recent READ recent WRITE setRecent NOTIFY recentChanged FINAL)
    Q_PROPERTY(int count READ count NOTIFY countChanged FINAL)
    // The engine of the current query tab: snippets for other engines are left out ("" = all).
    Q_PROPERTY(QString driverId READ driverId WRITE setDriverId NOTIFY driverIdChanged FINAL)
    // "all", "actions", "objects", "history", "snippets": what the typed prefix asks for.
    Q_PROPERTY(QString mode READ mode NOTIFY queryChanged FINAL)
    // Sessions are still searching for objects.
    Q_PROPERTY(bool busy READ isBusy NOTIFY busyChanged FINAL)
    // What to say when there are no rows ("" while searching).
    Q_PROPERTY(QString emptyText READ emptyText NOTIFY emptyTextChanged FINAL)

public:
    enum Role : quint16 {
        KindRole = Qt::UserRole + 1, // "action", "object", "history", "snippet"
        KeyRole, // the command id; "object:…" / "history:…" / "snippet:…"
        TitleRole,
        DetailRole, // the category; schema / database and session; session and time
        ShortcutRole, // native text, "" if none
        IconRole,
        MatchesRole, // positions in the title that matched (for highlighting)
        SectionRole, // "Recent" / "Actions" / "Objects" / "History" / "Snippets"
    };
    Q_ENUM(Role)

    static constexpr int MaxRecent = 12;
    static constexpr int MaxObjects = 30; // shown, of all sessions together
    static constexpr int MaxHistory = 30;
    static constexpr int RecentHistory = 5; // with nothing typed
    static constexpr int SearchDelayMs = 120;

    explicit PaletteModel(QObject *parent = nullptr);

    // The sources (CommandRegistry::instance() by default; the others from the AppContext when
    // created by QML). Any may be null.
    void setRegistry(CommandRegistry *registry);
    void setObjectSearch(ObjectSearch *search);
    void setHistory(HistoryStore *history);
    void setSessions(SessionManager *sessions);
    void setSnippets(SnippetStore *snippets);

    QString query() const { return m_query; }
    void setQuery(const QString &query);
    QStringList recent() const { return m_recent; }
    void setRecent(const QStringList &recent);
    int count() const { return static_cast<int>(m_rows.size()); }
    QString driverId() const { return m_driverId; }
    void setDriverId(const QString &driverId);
    QString mode() const;
    bool isBusy() const;
    QString emptyText() const;

    // Runs the row: a command, or objectChosen / historyChosen. `alternate` (Shift+Enter) opens
    // an object's structure instead of its data.
    Q_INVOKABLE void activate(int row, bool alternate = false);
    // The row with `key`, -1 if none (to keep the selection when results arrive).
    Q_INVOKABLE int rowOf(const QString &key) const;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    void classBegin() override;
    void componentComplete() override { }

signals:
    void queryChanged();
    void recentChanged();
    void countChanged();
    void busyChanged();
    void emptyTextChanged();
    void driverIdChanged();
    void objectChosen(const QString &sessionId, const QVariantList &path, const QString &name,
                      const QString &icon, bool structure);
    void historyChosen(const QString &sessionId, const QString &sql);
    void snippetChosen(const QString &body);

private:
    struct Row
    {
        QString kind;
        QString key;
        QString title;
        QString detail;
        QString shortcut;
        QString icon;
        QList<int> matches;
        QString section;
        int score = 0;
        // Objects and history.
        QString sessionId;
        QString sessionName;
        ObjectPath path;
        QString sql; // a snippet's body too
    };

    void rebuild();
    void searchObjects();
    QList<Row> actionRows(const QString &text) const;
    QList<Row> objectRows(const QString &text) const;
    QList<Row> historyRows(const QString &text, int limit) const;
    QList<Row> snippetRows(const QString &text) const;
    QList<Row> recentRows(bool actions, bool objects) const;
    Row objectRow(const ObjectSearch::Hit &hit) const;
    int recentBoost(const QString &key) const;
    bool sessionExists(const QString &sessionId) const;
    QString sessionName(const QString &sessionId, const QString &fallback) const;
    void pushRecent(const QString &entry, const QString &key);
    void updateBusy();

    QPointer<CommandRegistry> m_registry;
    QPointer<ObjectSearch> m_objects;
    QPointer<HistoryStore> m_history;
    QPointer<SessionManager> m_sessions;
    QPointer<SnippetStore> m_snippets;
    QString m_driverId;
    QString m_query;
    QStringList m_recent;
    QStringList m_recentKeys; // m_recent's command ids and object keys, in the same order
    QList<Row> m_rows;
    QTimer m_searchDelay;
    bool m_busy = false;
};

} // namespace owl::app
