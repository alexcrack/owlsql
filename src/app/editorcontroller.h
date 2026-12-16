// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/dialect.h"
#include "sqlcompleter.h"

#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QQuickTextDocument>
#include <QTextCursor>
#include <QTimer>

#include <memory>

namespace owl::app {

class EditorHighlighter;

// The logic behind SqlEditor.qml (specs/sql-editor.md §1): highlighting of the TextArea's document
// and the statement index — where each statement starts and ends (the dialect's split()), which
// one the cursor is in (Ctrl+Enter's target, decision 092) and what Run current / all /
// selection send.
//   EditorController { textDocument: area.textDocument; driverId: "postgres";
//                      cursorPosition: area.cursorPosition; dark: Theme.dark }
class EditorController : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QQuickTextDocument *textDocument READ textDocument WRITE setTextDocument NOTIFY
                   textDocumentChanged FINAL)
    Q_PROPERTY(QString driverId READ driverId WRITE setDriverId NOTIFY driverIdChanged FINAL)
    Q_PROPERTY(bool dark READ isDark WRITE setDark NOTIFY darkChanged FINAL)
    Q_PROPERTY(int cursorPosition READ cursorPosition WRITE setCursorPosition NOTIFY
                   cursorPositionChanged FINAL)
    // The statement Ctrl+Enter runs: [start, end) in the document, -1 when there is none.
    Q_PROPERTY(int statementStart READ statementStart NOTIFY currentStatementChanged FINAL)
    Q_PROPERTY(int statementEnd READ statementEnd NOTIFY currentStatementChanged FINAL)
    Q_PROPERTY(int statementCount READ statementCount NOTIFY statementsChanged FINAL)
    // A server error marked in the document (sql-editor.md §6, decision 096): the underlined
    // range [errorStart, errorEnd) (-1 without a position), the gutter line and the message.
    // Edits elsewhere move it; editing its statement clears it.
    Q_PROPERTY(bool hasError READ hasError NOTIFY errorChanged FINAL)
    Q_PROPERTY(int errorStart READ errorStart NOTIFY errorChanged FINAL)
    Q_PROPERTY(int errorEnd READ errorEnd NOTIFY errorChanged FINAL)
    Q_PROPERTY(int errorLine READ errorLine NOTIFY errorChanged FINAL)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY errorChanged FINAL)
    // Completion (sql-editor.md §4): names from this session's catalog for `database` (empty:
    // the session's own); without a session, keywords only.
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY sessionIdChanged FINAL)
    Q_PROPERTY(QString database READ database WRITE setDatabase NOTIFY databaseChanged FINAL)
    Q_PROPERTY(owl::app::SqlCompleter *completer READ completer CONSTANT FINAL)

public:
    explicit EditorController(QObject *parent = nullptr);
    ~EditorController() override;

    QQuickTextDocument *textDocument() const { return m_textDocument; }
    void setTextDocument(QQuickTextDocument *document);
    QString driverId() const { return m_driverId; }
    void setDriverId(const QString &id);
    bool isDark() const;
    void setDark(bool dark);
    int cursorPosition() const { return m_cursor; }
    void setCursorPosition(int position);
    int statementStart() const { return m_current.start >= 0 ? int(m_current.start) : -1; }
    int statementEnd() const
    {
        return m_current.start >= 0 ? int(m_current.start + m_current.length) : -1;
    }
    int statementCount() const;
    bool hasError() const { return !m_errorMessage.isEmpty(); }
    int errorStart() const;
    int errorEnd() const;
    int errorLine() const;
    QString errorMessage() const { return m_errorMessage; }
    QString sessionId() const { return m_sessionId; }
    void setSessionId(const QString &id);
    QString database() const { return m_database; }
    void setDatabase(const QString &database);
    SqlCompleter *completer() const { return m_completer; }

    // Marks the statement [statementStart, statementEnd) as failed at `position` (-1: no place).
    Q_INVOKABLE void markError(int position, int statementStart, int statementEnd,
                               const QString &message);
    Q_INVOKABLE void clearError();

    // For tests and other owners: the document and dialect without QML.
    void setDocument(QTextDocument *document);
    void setDialect(const IDialect *dialect);
    EditorHighlighter *highlighter() const { return m_highlighter.get(); }
    QTextDocument *document() const { return m_document; }
    const IDialect *dialect() const;
    // The statement completion works in at `position` of `text` (the document's): the one around
    // it, or the one it ends (the cursor after "FROM "), or the empty one after a ';'. Uses the
    // statement index — refreshed first unless the document is large, where the last one is
    // close enough.
    StatementSpan statementAround(const QString &text, int position);

    // The statement at `position`: inside one or touching its end (the cursor just after the
    // ';'); in between, the one before or after when no blank line separates them. -1: none.
    Q_INVOKABLE int statementIndexAt(int position) const;
    // What a run sends: [{ sql, start }] — "current" (the cursor's statement), "all", or
    // "selection" (the statements in [selectionStart, selectionEnd), cut to it).
    Q_INVOKABLE QVariantList statementsFor(const QString &scope, int selectionStart = -1,
                                           int selectionEnd = -1);
    // The 0-based line of a document position (for the gutter marker).
    Q_INVOKABLE int lineAt(int position) const;

signals:
    void textDocumentChanged();
    void driverIdChanged();
    void darkChanged();
    void cursorPositionChanged();
    void currentStatementChanged();
    void statementsChanged();
    void errorChanged();
    void sessionIdChanged();
    void databaseChanged();

private:
    void contentsChanged();
    void contentsChange(int position, int removed, int added);
    void reindex(); // splits now when stale (before a run)
    void reindexInBackground(); // after edits: off the main thread
    void applyIndex(const QString &text, const QList<StatementSpan> &spans, int revision);
    void updateCurrent();

    QPointer<QQuickTextDocument> m_textDocument;
    QPointer<QTextDocument> m_document;
    QMetaObject::Connection m_connection;
    QMetaObject::Connection m_changeConnection;
    QTextCursor m_errorStatement; // its selection follows edits
    QTextCursor m_errorRange;
    QString m_errorMessage;
    std::unique_ptr<EditorHighlighter> m_highlighter;
    QString m_driverId;
    QString m_sessionId;
    QString m_database;
    SqlCompleter *m_completer; // a child
    const IDialect *m_dialect = nullptr; // set directly (tests)
    int m_cursor = 0;
    bool m_stale = true;
    quint64 m_generation = 0; // the latest index wanted; older background results are dropped
    QList<StatementSpan> m_spans;
    QString m_text; // the indexed text
    StatementSpan m_current{.start = -1, .length = 0};
    QTimer m_indexTimer;
};

} // namespace owl::app
