// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "import/csvreader.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QVariantList>
#include <QVariantMap>

#include <atomic>
#include <memory>

namespace owl {
class ConnectionWorker;
}

namespace owl::app {

class Session;
class SessionManager;

// Import CSV (specs/export-import.md §4, §5, decision 246): a CSV file's rows into an existing
// table, on a connection of its own, in one transaction — all rows or none. The Import dialog's
// model.
//
// `options` is how the file is read: "delimiter" (a character, or "tab"), "quote", "encoding",
// "header", "skipLines" (CsvFormat), and how values are read: "nullText" (this text is NULL),
// "emptyIsNull" (an empty field is NULL; default true). `mapping` gives each table column its
// source: a CSV column's index (from 0), Default (left out of the INSERT) or Null; columns it
// doesn't name are left out. The rows go in batches of up to 500 rows per INSERT with bound
// parameters, each batch in a savepoint: when one fails, its rows are tried one by one to find
// the line, then everything is rolled back.
class CsvImport : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY targetChanged FINAL)
    // The database the connection is on; empty: the session's.
    Q_PROPERTY(QString database READ database WRITE setDatabase NOTIFY targetChanged FINAL)
    Q_PROPERTY(QVariantList table READ table WRITE setTable NOTIFY targetChanged FINAL)
    Q_PROPERTY(QString file READ file WRITE setFile NOTIFY fileChanged FINAL)
    Q_PROPERTY(QVariantMap options READ options WRITE setOptions NOTIFY fileChanged FINAL)
    // { tableColumn: source } (Source values or a CSV column's index).
    Q_PROPERTY(QVariantMap mapping READ mapping WRITE setMapping NOTIFY mappingChanged FINAL)
    // DELETE FROM the table first, in the same transaction.
    Q_PROPERTY(bool deleteFirst READ deleteFirst WRITE setDeleteFirst NOTIFY mappingChanged FINAL)
    // The table's columns, read by loadTable(): [{ name, type, kind (ValueKind), nullable,
    // hasDefault, generated, required }]
    // (required: neither nullable nor with a default, generated or auto-incremented).
    Q_PROPERTY(QVariantList columns READ columns NOTIFY columnsChanged FINAL)
    // The CSV's column names (its header, else "Column 1"…), read by preview().
    Q_PROPERTY(QStringList csvColumns READ csvColumns NOTIFY fileChanged FINAL)
    Q_PROPERTY(State state READ state NOTIFY progressChanged FINAL)
    Q_PROPERTY(bool running READ isRunning NOTIFY progressChanged FINAL)
    Q_PROPERTY(qint64 rows READ rows NOTIFY progressChanged FINAL) // inserted so far
    Q_PROPERTY(qint64 line READ line NOTIFY progressChanged FINAL) // read up to
    Q_PROPERTY(qint64 elapsedMs READ elapsedMs NOTIFY progressChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY progressChanged FINAL)
    // The line of the row that failed, 0 when the failure isn't a row's.
    Q_PROPERTY(qint64 errorLine READ errorLine NOTIFY progressChanged FINAL)

public:
    enum class State : quint8 { Idle, Running, Finished, Cancelled, Failed };
    Q_ENUM(State)
    enum Source : qint8 { Default = -1, Null = -2 };
    Q_ENUM(Source)

    explicit CsvImport(QObject *parent = nullptr);
    explicit CsvImport(SessionManager *sessions, QObject *parent = nullptr);
    ~CsvImport() override;

    QString sessionId() const { return m_sessionId; }
    void setSessionId(const QString &id);
    QString database() const { return m_database; }
    void setDatabase(const QString &database);
    QVariantList table() const { return m_table; }
    void setTable(const QVariantList &table);
    QString file() const { return m_file; }
    void setFile(const QString &file);
    QVariantMap options() const { return m_options; }
    void setOptions(const QVariantMap &options);
    QVariantMap mapping() const { return m_mapping; }
    void setMapping(const QVariantMap &mapping);
    bool deleteFirst() const { return m_deleteFirst; }
    void setDeleteFirst(bool on);
    QVariantList columns() const { return m_columns; }
    QStringList csvColumns() const { return m_csvColumns; }

    State state() const { return m_state; }
    bool isRunning() const { return m_state == State::Running; }
    qint64 rows() const { return m_rows; }
    qint64 line() const { return m_line; }
    qint64 elapsedMs() const;
    QString error() const { return m_error; }
    qint64 errorLine() const { return m_errorLine; }
    // The connection's tab id while running (tests): empty when none is open.
    QString connectionId() const { return m_tabId; }

    // The file's format guessed from its first 64 KB: { delimiter ("tab" for a tab), quote,
    // encoding, header }; empty when the file can't be read.
    Q_INVOKABLE QVariantMap detect() const;
    // The first `rows` records after the header, read with `options`: { columns (as
    // csvColumns), rows [[text]], lines [line of each row], error }. Sets csvColumns.
    Q_INVOKABLE QVariantMap preview(int rows = 100);
    // Reads the table's columns (columnsChanged); then autoMapping() fills an empty mapping.
    Q_INVOKABLE void loadTable();
    // Each table column to the CSV column of the same name (case, `_` and spaces ignored), else
    // to the one at its position when the file has no header, else Default.
    Q_INVOKABLE QVariantMap autoMapping() const;
    // What stops Import: required columns left to Default, no column mapped.
    Q_INVOKABLE QStringList problems() const;
    // Whether `text` from the file reads as a value of `column`'s type (the preview marks the
    // cells that don't): numbers, booleans and binary must parse; other types are the server's
    // to convert. NULL text and empty text read as NULL are fine.
    Q_INVOKABLE bool convertible(const QString &column, const QString &text) const;
    // The INSERT as the import runs it, for one row (the production confirmation); empty without
    // a session or a mapped column.
    Q_INVOKABLE QString statementPreview() const;
    // Encoding names for the dialog, UTF-8 first.
    Q_INVOKABLE QStringList encodings() const { return CsvReader::encodings(); }
    // Imports the file; progressChanged as it goes, finished() when committed.
    Q_INVOKABLE void start();
    // Stops after the current batch and rolls back.
    Q_INVOKABLE void cancel();

    // Rows per INSERT for `columns` bound parameters each on `driverId`'s engine: 500, fewer
    // when its limit of parameters per statement needs it.
    static int rowsPerStatement(const QString &driverId, int columns);

signals:
    void targetChanged();
    void fileChanged();
    void mappingChanged();
    void columnsChanged();
    void progressChanged();
    // Done: the rows are committed.
    void finished();

private:
    struct Outcome;
    Session *session() const;
    CsvFormat format() const;
    void finish(State state, const QString &error = {}, qint64 errorLine = 0);
    void release();

    QPointer<SessionManager> m_sessions;
    QString m_sessionId;
    QString m_database;
    QVariantList m_table;
    QString m_file;
    QVariantMap m_options;
    QVariantMap m_mapping;
    bool m_deleteFirst = false;
    QVariantList m_columns;
    QStringList m_csvColumns;

    State m_state = State::Idle;
    qint64 m_rows = 0;
    qint64 m_line = 0;
    QString m_error;
    qint64 m_errorLine = 0;
    QElapsedTimer m_timer;
    qint64 m_finalElapsed = 0;
    QString m_tabId;
    QPointer<ConnectionWorker> m_worker;
    std::shared_ptr<std::atomic_bool> m_cancel;
    int m_generation = 0; // answers of an earlier run are dropped
};

} // namespace owl::app
