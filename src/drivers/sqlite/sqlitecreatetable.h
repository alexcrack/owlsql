// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace owl::sqlite {

// What SQLite's PRAGMAs don't report about a table, read from its CREATE TABLE text (decision
// 215): CHECK constraints (column and table level), each column's COLLATE, generated expression
// and kind, and the AUTOINCREMENT column. The structure editor's rebuild recreates the table from
// it, so a text it can't follow is reported as unparsed rather than guessed at.
struct CreateTableInfo
{
    struct Column
    {
        QString name;
        QString collation;
        QString generatedExpr;
        bool generatedStored = false;
        bool autoincrement = false;
    };
    struct Check
    {
        QString name; // empty: unnamed
        QString expression;
    };
    QList<Column> columns; // in declaration order
    QList<Check> checks; // column and table checks, in declaration order
};

std::optional<CreateTableInfo> parseCreateTable(const QString &sql);

// A view's CREATE VIEW text split into its column list and its query (decision 254): what the
// view editor edits and creates again. nullopt when the text isn't a CREATE VIEW it can follow.
struct CreateViewInfo
{
    QStringList columnNames;
    QString query; // from SELECT / WITH / VALUES on, without a trailing ';'
};

std::optional<CreateViewInfo> parseCreateView(const QString &sql);

// A trigger's CREATE TRIGGER text (decision 259): what the trigger editor edits and creates
// again. nullopt when the text isn't a CREATE TRIGGER it can follow.
struct CreateTriggerInfo
{
    QString name;
    QString timing; // BEFORE (also when left out), AFTER, INSTEAD OF
    QString event; // INSERT, UPDATE, DELETE
    QStringList updateColumns;
    QString table;
    QString when; // the condition as written, without WHEN
    QString body; // the statements between BEGIN and END, as written
};

std::optional<CreateTriggerInfo> parseCreateTrigger(const QString &sql);

} // namespace owl::sqlite
