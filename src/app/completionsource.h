// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalogcache.h"
#include "owl/core/completion.h"

#include <QPointer>
#include <QSet>

namespace owl::app {

// Completion's view of one database's catalog (sql-editor.md §4.5): what the session's
// CatalogCache holds, walked generically — database → schemas (PostgreSQL) or the databases
// themselves (MySQL, SQLite) → the tables / views / matviews groups → objects; columns from
// TableDef. load() starts the next load each missing piece needs; the cache's loaded() signal
// then says to complete again.
class CatalogCompletionSource : public CompletionSource
{
public:
    // `database`: the one the editor runs in (empty or unknown: the connection's own).
    CatalogCompletionSource(CatalogCache *cache, QString database);

    std::optional<QStringList> schemas() const override;
    std::optional<QStringList> defaultSchemas() const override;
    std::optional<QList<CompletionObject>> objects(const QString &schema) const override;
    std::optional<QList<CompletionColumn>> columns(const CompletionObject &object) const override;
    std::optional<QList<CompletionForeignKey>>
    foreignKeys(const CompletionObject &object) const override;
    std::optional<QList<CompletionFunction>> functions(const QString &schema) const override;
    std::optional<QList<CompletionObject>> search(const QString &text) const override;

    void load(const QList<CompletionNeed> &needs);
    CatalogCache *cache() const { return m_cache; }
    // A load failed (it isn't asked for again), or the cache was cleared (everything may be). A
    // failed search fails them all.
    void noteFailed(CatalogCache::What what, const ObjectPath &path);
    void forgetFailures() { m_failed.clear(); }

private:
    struct Located
    {
        CompletionObject object;
        ObjectPath path;
    };

    std::optional<ObjectPath> databasePath() const;
    std::optional<bool> hasSchemas() const; // nullopt: not known yet
    // The node whose children are a schema's groups; nullopt: not known yet; empty: no such schema.
    std::optional<ObjectPath> containerOf(const QString &schema) const;
    std::optional<QList<Located>> located(const QString &schema) const;
    // The cached TableDef of an object; nullopt: not loaded yet; a default one: none to load.
    std::optional<TableDef> tableOf(const CompletionObject &object) const;
    // A schema's functions group; nullopt: not known yet; empty: it has none.
    std::optional<ObjectPath> functionsGroup(const QString &schema) const;
    // Loads `path`'s children unless cached, loading or failed before. True when they're cached.
    bool ensureChildren(const ObjectPath &path);
    static QString key(CatalogCache::What what, const ObjectPath &path);
    // Loads up to `schema`'s groups; true when they're cached.
    bool loadContainer(const QString &schema);
    void loadObjects(const QString &schema);

    QPointer<CatalogCache> m_cache;
    QString m_database;
    QSet<QString> m_failed; // loads that failed: not asked again until the cache is invalidated
};

} // namespace owl::app
