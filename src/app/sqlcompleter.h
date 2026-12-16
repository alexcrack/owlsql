// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/completion.h"

#include <QAbstractListModel>
#include <QPointer>
#include <QQmlEngine>
#include <QTimer>

#include <memory>

namespace owl {
class CatalogCache;
}

namespace owl::app {

class CatalogCompletionSource;
class EditorController;
class SessionManager;

// The SQL editor's completion (sql-editor.md §4): the popup's rows, and when it opens, refreshes
// and closes. EditorController owns one (`controller.completer`) and tells it about edits and
// cursor moves; the names come from the editor's session and database, through the session's
// catalog cache (loaded on demand: the rows fill in as the loads arrive).
class SqlCompleter : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by EditorController")
    // The popup is open (it shows when there are rows too).
    Q_PROPERTY(bool active READ isActive NOTIFY activeChanged FINAL)
    // Where the completed word starts in the document (the popup's place).
    Q_PROPERTY(int position READ position NOTIFY positionChanged FINAL)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged FINAL)
    // Some row has a signature or description: the popup shows its detail strip.
    Q_PROPERTY(bool hasDetails READ hasDetails NOTIFY countChanged FINAL)

public:
    enum Role : quint16 {
        LabelRole = Qt::UserRole + 1,
        DetailRole,
        KindRole, // "keyword", "schema", "table", "view", "matview", "column", "function", "join"
        IconRole, // "iconName": a Tabler icon
        MatchesRole, // positions in the label that match what is typed
        SignatureRole, // the detail strip: "lower(text) → text", "orders.total  numeric"…
        DescriptionRole,
    };

    explicit SqlCompleter(EditorController *editor);
    ~SqlCompleter() override;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool isActive() const { return m_active; }
    int position() const { return m_start; }
    bool hasDetails() const;

    // Ctrl+Space: opens the popup here, whatever the context (keywords included).
    Q_INVOKABLE void complete();
    Q_INVOKABLE void close();
    // Replaces the completed word with row `row`'s text; the cursor position after it (between a
    // function's parentheses), or -1.
    Q_INVOKABLE int accept(int row);

    // The session and database whose catalog names come from (empty: keywords only).
    void setSession(const QString &sessionId, const QString &database);
    // For tests: a source instead of the session's, the sessions without an AppContext.
    void setSource(CompletionSource *source);
    void setSessionManager(SessionManager *sessions);
    void setKeywordCase(KeywordCase keywordCase) { m_keywordCase = keywordCase; }
    void setAutoComplete(bool on) { m_autoComplete = on; }

    // From the editor: an edit (typing may open the popup) and a cursor move (it may close it).
    void contentsChange(int position, int removed, int added);
    void cursorMoved();

signals:
    void activeChanged();
    void positionChanged();
    void countChanged();

private:
    void refresh(); // completes again at the cursor (the popup open)
    void autoTrigger(); // after typing: opens the popup where it may
    // Runs the engine at the cursor; nullopt when there is no document.
    std::optional<CompletionResult> run(qsizetype *statementStart);
    void show(const CompletionResult &result, qsizetype statementStart);
    void setActive(bool active);
    const CompletionSource *source();
    void catalogLoaded();
    KeywordCase keywordCase() const;
    bool autoComplete() const;
    void remember(const CompletionItem &item); // ranks it higher next time (this session)

    EditorController *m_editor;
    QString m_sessionId;
    QString m_database;
    std::unique_ptr<CatalogCompletionSource> m_catalogSource;
    QPointer<CatalogCache> m_watched;
    CompletionSource *m_testSource = nullptr;
    QPointer<SessionManager> m_sessions; // set by tests; else AppContext's
    std::optional<KeywordCase> m_keywordCase; // set by tests; else the setting
    std::optional<bool> m_autoComplete;
    QList<CompletionItem> m_items;
    bool m_active = false;
    bool m_explicit = false; // opened by Ctrl+Space: keyword contexts too
    bool m_accepting = false;
    int m_start = 0; // the completed word in the document
    int m_end = 0;
    int m_typedAt = -1; // where the last typed character went (auto trigger)
    QTimer m_refreshTimer; // after an edit, once the cursor has moved
    QTimer m_triggerTimer;
};

} // namespace owl::app
