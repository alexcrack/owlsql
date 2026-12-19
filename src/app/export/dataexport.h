// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "export/exportwriter.h"
#include "resultmodel.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QStringEncoder>
#include <QUrl>

#include <memory>
#include <optional>

class QSaveFile;

namespace owl {
class ConnectionWorker;
class IDialect;
class QueryJob;
struct ColumnInfo;
struct RowBatch;
} // namespace owl

namespace owl::app {

class Session;
class SessionManager;

// Export (specs/export-import.md §3, decision 246): writes every row of a table or a query to
// a file in one format, streamed, on a connection of its own. The Export dialog's model.
//
// The source is one of: `table` (an ObjectPath as a list) with `where` and `orderBy` (the object
// tab's browse query without LIMIT), `statement` with `params` (a query result run again), or
// `model` (a query result's rows as the grid has them). `columns` picks and orders the columns
// by name; empty: all. Reading uses no preview limit, so values are never cut short (but a
// model's are as the grid has them). The file is a QSaveFile: it appears only when complete.
class DataExport : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY sourceChanged FINAL)
    // The database the connection is on; empty: the session's.
    Q_PROPERTY(QString database READ database WRITE setDatabase NOTIFY sourceChanged FINAL)
    Q_PROPERTY(QVariantList table READ table WRITE setTable NOTIFY sourceChanged FINAL)
    Q_PROPERTY(QString where READ where WRITE setWhere NOTIFY sourceChanged FINAL)
    // [{column, descending}]
    Q_PROPERTY(QVariantList orderBy READ orderBy WRITE setOrderBy NOTIFY sourceChanged FINAL)
    Q_PROPERTY(QString statement READ statement WRITE setStatement NOTIFY sourceChanged FINAL)
    // As QueryRunner keeps them: [{value, isNull}], bound positionally.
    Q_PROPERTY(QVariantList params READ params WRITE setParams NOTIFY sourceChanged FINAL)
    Q_PROPERTY(owl::app::ResultModel *model READ model WRITE setModel NOTIFY sourceChanged FINAL)
    Q_PROPERTY(QStringList columns READ columns WRITE setColumns NOTIFY sourceChanged FINAL)
    // "csv", "tsv", "json", "jsonl", "sql"
    Q_PROPERTY(QString format READ format WRITE setFormat NOTIFY formatChanged FINAL)
    // The format's options (exportwriter.h's makeExportWriter()), and "encoding" (default
    // UTF-8), "bom"; for "sql", "createTable" (a table source: its DDL first).
    Q_PROPERTY(QVariantMap options READ options WRITE setOptions NOTIFY formatChanged FINAL)
    Q_PROPERTY(QString file READ file WRITE setFile NOTIFY formatChanged FINAL)
    Q_PROPERTY(State state READ state NOTIFY progressChanged FINAL)
    Q_PROPERTY(bool running READ isRunning NOTIFY progressChanged FINAL)
    Q_PROPERTY(qint64 rows READ rows NOTIFY progressChanged FINAL)
    Q_PROPERTY(qint64 bytes READ bytes NOTIFY progressChanged FINAL)
    Q_PROPERTY(qint64 elapsedMs READ elapsedMs NOTIFY progressChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY progressChanged FINAL)

public:
    enum class State : quint8 { Idle, Running, Finished, Cancelled, Failed };
    Q_ENUM(State)

    // Rows formatted per step for a model source, between events.
    static constexpr int ModelChunk = 2000;

    // The app's SessionManager (AppContext).
    explicit DataExport(QObject *parent = nullptr);
    // `sessions` may be null (tests): only a model can be exported.
    explicit DataExport(SessionManager *sessions, QObject *parent = nullptr);
    ~DataExport() override;

    QString sessionId() const { return m_sessionId; }
    void setSessionId(const QString &id);
    QString database() const { return m_database; }
    void setDatabase(const QString &database);
    QVariantList table() const { return m_table; }
    void setTable(const QVariantList &table);
    QString where() const { return m_where; }
    void setWhere(const QString &where);
    QVariantList orderBy() const { return m_orderBy; }
    void setOrderBy(const QVariantList &orderBy);
    QString statement() const { return m_statement; }
    void setStatement(const QString &statement);
    QVariantList params() const { return m_params; }
    void setParams(const QVariantList &params);
    ResultModel *model() const { return m_model; }
    void setModel(ResultModel *model);
    QStringList columns() const { return m_columns; }
    void setColumns(const QStringList &columns);
    QString format() const { return m_format; }
    void setFormat(const QString &format);
    QVariantMap options() const { return m_options; }
    void setOptions(const QVariantMap &options);
    QString file() const { return m_file; }
    void setFile(const QString &file);

    State state() const { return m_state; }
    bool isRunning() const { return m_state == State::Running; }
    qint64 rows() const { return m_rows; }
    qint64 bytes() const { return m_bytes; }
    qint64 elapsedMs() const;
    QString error() const { return m_error; }
    // The connection's tab id while running (tests): empty when none is open.
    QString connectionId() const { return m_tabId; }

    // The statement a table source reads (empty for other sources, or without a session).
    QString sourceSql() const;
    // The first `rows` rows of `model` as the format would write them (the dialog's preview),
    // with `columns` applied; nothing is read.
    Q_INVOKABLE QString preview(owl::app::ResultModel *model, int rows = 20) const;
    // Writes the source to `file`; progressChanged as it goes.
    Q_INVOKABLE void start();
    // Stops reading; the file is not written.
    Q_INVOKABLE void cancel();
    // The statement or object as one line, for the dialog's Rows.
    Q_INVOKABLE QString sourceText() const;

    // For the dialog: encodings QStringEncoder knows (UTF-8 first), files and folders.
    Q_INVOKABLE static QStringList encodings();
    Q_INVOKABLE static bool fileExists(const QString &path);
    Q_INVOKABLE static QString defaultFolder(); // Documents, else home
    Q_INVOKABLE static QString folderOf(const QString &path);
    Q_INVOKABLE static QString fileNameOf(const QString &path);
    Q_INVOKABLE static QUrl fileUrl(const QString &path);

signals:
    void sourceChanged();
    void formatChanged();
    void progressChanged();
    // Done: the file is written.
    void finished();

private:
    Session *session() const;
    const IDialect *dialect() const;
    std::unique_ptr<ExportWriter> writer(const QString &prologue) const;
    // Column indexes of `available` in `m_columns` order (all of them when empty).
    QList<int> pick(const QStringList &available) const;
    void startReading(const QString &prologue);
    void columnsReady(const QList<ColumnInfo> &columns, int resultIndex);
    void rowsReady(const RowBatch &batch);
    void modelStep(int from);
    bool write(const QString &text);
    void finish(State state, const QString &error = {});
    void release();

    QPointer<SessionManager> m_sessions;
    QString m_sessionId;
    QString m_database;
    QVariantList m_table;
    QString m_where;
    QVariantList m_orderBy;
    QString m_statement;
    QVariantList m_params;
    QPointer<ResultModel> m_model;
    QStringList m_columns;
    QString m_format = QStringLiteral("csv");
    QVariantMap m_options;
    QString m_file;

    State m_state = State::Idle;
    QString m_error;
    qint64 m_rows = 0;
    qint64 m_bytes = 0;
    QElapsedTimer m_timer;
    qint64 m_finalElapsed = -1;
    quint64 m_generation = 0;

    QString m_tabId; // the connection's, while running
    std::unique_ptr<QSaveFile> m_out;
    std::optional<QStringEncoder> m_encoder;
    std::unique_ptr<ExportWriter> m_writer;
    QList<int> m_picked; // source column of each written column
    bool m_begun = false; // the first result's columns were written
    bool m_inFirst = false; // rows arriving belong to the first result
    QPointer<ConnectionWorker> m_worker;
    QPointer<QueryJob> m_job;
};

} // namespace owl::app
