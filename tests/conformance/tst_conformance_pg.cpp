// SPDX-License-Identifier: GPL-3.0-or-later
// The driver conformance suite against a PostgreSQL server (tests/support/testserver.h).
#include "conformance.h"
#include "sshtestserver.h"
#include "testserver.h"

using namespace Qt::StringLiterals;

int main(int argc, char *argv[])
{
    owl::test::TestServer server = owl::test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
    std::shared_ptr<owl::app::SshTunnel> tunnel = owl::test::viaSshIfAsked(server);
    owl::conformance::Fixtures f;
    f.driverId = u"postgres"_s;
    f.pluginDirectory = QStringLiteral(OWL_DRIVER_DIR);
    f.params = server.params;
    f.route = tunnel;
    f.skipReason = server.skipReason;
    f.setupError = server.error;

    f.selectScalars
        = uR"(SELECT 42, 4611686018427387904, -7, 2.5::float8, 'Ωmega 🦉', NULL, '', '\x00ff10'::bytea)"_s;
    f.generateRows = [](int n) {
        return u"SELECT x FROM generate_series(1, %1) AS x"_s.arg(n);
    };
    f.bigText = [](int n) {
        return u"SELECT repeat('x', %1)"_s.arg(n);
    };
    f.runaway = u"SELECT pg_sleep(60)"_s;
    f.selectThreeParams = u"SELECT $1::int8, $2::text, $3::text"_s;
    f.syntaxError = u"SELECT 1 FROM WHERE"_s;
    f.syntaxErrorPosition = 14; // "WHERE"
    f.createUniqueTable = u"CREATE TEMP TABLE owl_conf (x integer UNIQUE)"_s;
    f.insertThreeRows = u"INSERT INTO owl_conf VALUES (1), (2), (3)"_s;
    f.insertDuplicate = u"INSERT INTO owl_conf VALUES (1)"_s;
    f.updateAllRows = u"UPDATE owl_conf SET x = x + 10"_s;
    f.writeStatement = u"CREATE TEMP TABLE owl_conf_ro (x integer)"_s;
    f.createWalkTable = u"CREATE TABLE public.owl_conf_walk (id int PRIMARY KEY)"_s;
    f.dropWalkTable = u"DROP TABLE IF EXISTS public.owl_conf_walk"_s;
    f.createTablesContainer
        = {u"CREATE SCHEMA owl_conf_tables"_s,
           u"CREATE TABLE owl_conf_tables.parent (id int PRIMARY KEY, name text NOT NULL UNIQUE)"_s,
           u"CREATE TABLE owl_conf_tables.child (id serial PRIMARY KEY, parent_id int "
           u"REFERENCES owl_conf_tables.parent (id) ON DELETE CASCADE, qty int CHECK (qty > 0))"_s,
           u"CREATE INDEX child_qty ON owl_conf_tables.child (qty)"_s,
           u"CREATE FUNCTION owl_conf_tables.touch() RETURNS trigger LANGUAGE plpgsql "
           u"AS $$BEGIN RETURN NEW; END$$"_s,
           u"CREATE TRIGGER child_touch BEFORE INSERT ON owl_conf_tables.child "
           u"FOR EACH ROW EXECUTE FUNCTION owl_conf_tables.touch()"_s,
           u"CREATE VIEW owl_conf_tables.child_view AS SELECT id, qty FROM owl_conf_tables.child"_s,
           u"CREATE MATERIALIZED VIEW owl_conf_tables.child_mv AS "
           u"SELECT id FROM owl_conf_tables.child"_s};
    f.dropTablesContainer = {u"DROP SCHEMA IF EXISTS owl_conf_tables CASCADE"_s};
    f.tablesContainer = [database = f.params.database](const QString &name) {
        return owl::ObjectPath{{{.kind = owl::kind::Database, .name = database, .oid = {}},
                                {.kind = owl::kind::Schema, .name = name, .oid = {}}}};
    };
    return owl::conformance::runConformance(argc, argv, f);
}
