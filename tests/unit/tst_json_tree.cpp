// SPDX-License-Identifier: GPL-3.0-or-later
// The JSON editor's constructor mode (M2.1b-3): parsing that keeps key order and number digits,
// writing back, and the tree edits — keys, values, types, add, remove, move.
#include "jsontreemodel.h"

#include <QAbstractItemModelTester>
#include <QTest>

using namespace Qt::StringLiterals;
using owl::app::JsonTreeModel;

class TestJsonTree : public QObject
{
    Q_OBJECT

    static QString role(const QModelIndex &index, JsonTreeModel::Role r)
    {
        return index.data(r).toString();
    }

private slots:
    void roundTripKeepsOrderAndDigits_data()
    {
        QTest::addColumn<QString>("compact");
        QTest::newRow("object order") << u"{\"z\":1,\"a\":2,\"m\":{\"y\":true,\"b\":null}}"_s;
        QTest::newRow("big and precise numbers")
            << u"[9007199254740993,0.1000000000000000055511151231257827,-1.5e+300,0]"_s;
        QTest::newRow("escapes and unicode")
            << u"{\"s\":\"quote \\\" back \\\\ nl \\n tab \\t ctl \\u0001 🦉 ü\"}"_s;
        QTest::newRow("empty containers") << u"{\"o\":{},\"a\":[],\"e\":\"\"}"_s;
        QTest::newRow("scalar document") << u"\"just text\""_s;
        QTest::newRow("duplicate keys kept") << u"{\"a\":1,\"a\":2}"_s;
    }

    void roundTripKeepsOrderAndDigits()
    {
        QFETCH(QString, compact);
        JsonTreeModel model;
        QAbstractItemModelTester tester(&model);
        QVERIFY2(model.load(compact), qPrintable(model.error()));
        QCOMPARE(model.toJson(true), compact);
        // Pretty output parses back to the same document.
        JsonTreeModel again;
        QVERIFY(again.load(model.toJson(false)));
        QCOMPARE(again.toJson(true), compact);
        QVERIFY(!model.isModified());
    }

    void pretty()
    {
        JsonTreeModel model;
        QVERIFY(model.load(u" { \"a\" : [ 1 , { } ] , \"b\" : \"x\" } "_s));
        QCOMPARE(model.toJson(false), u"{\n  \"a\": [\n    1,\n    {}\n  ],\n  \"b\": \"x\"\n}"_s);
    }

    void errors_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("where");
        QTest::newRow("trailing comma") << u"{\"a\":1,}"_s << u"line 1, column 8"_s;
        QTest::newRow("missing colon") << u"{\n  \"a\" 1}"_s << u"line 2, column 7"_s;
        QTest::newRow("single quotes") << u"{'a':1}"_s << u"line 1, column 2"_s;
        QTest::newRow("leading zero") << u"[01]"_s << u"line 1, column 2"_s;
        QTest::newRow("after value") << u"1 2"_s << u"line 1, column 3"_s;
        QTest::newRow("unterminated") << u"\"abc"_s << u"Unterminated"_s;
        QTest::newRow("empty") << QString() << u"Unexpected end"_s;
    }

    void errors()
    {
        QFETCH(QString, text);
        QFETCH(QString, where);
        JsonTreeModel model;
        QVERIFY(model.load(u"{\"keep\":1}"_s));
        QVERIFY(!model.load(text));
        QVERIFY2(model.error().contains(where), qPrintable(model.error()));
        QCOMPARE(model.toJson(true), u"{\"keep\":1}"_s); // the old document stays
        QVERIFY(model.load(u"[]"_s));
        QCOMPARE(model.error(), QString());
    }

    void edits()
    {
        JsonTreeModel model;
        QAbstractItemModelTester tester(&model);
        QVERIFY(model.load(u"{\"name\":\"owl\",\"n\":1,\"tags\":[\"a\",\"b\"]}"_s));
        const QModelIndex doc = model.index(0, 0);
        QCOMPARE(model.rowCount(doc), 3);
        QCOMPARE(role(doc, JsonTreeModel::TypeRole), u"object"_s);
        QVERIFY(!doc.data(JsonTreeModel::RemovableRole).toBool());
        const QModelIndex name = model.index(0, 0, doc);
        const QModelIndex n = model.index(1, 0, doc);
        const QModelIndex tags = model.index(2, 0, doc);
        QCOMPARE(role(name, JsonTreeModel::KeyRole), u"name"_s);
        QVERIFY(name.data(JsonTreeModel::KeyEditableRole).toBool());
        QVERIFY(!model.index(0, 0, tags).data(JsonTreeModel::KeyEditableRole).toBool());

        QVERIFY(model.setKey(name, u"title"_s));
        QVERIFY(model.isModified());
        QVERIFY(model.setValue(name, u"Owl \"SQL\""_s));
        QVERIFY(!model.setValue(n, u"1,5"_s)); // not a number
        QVERIFY(model.setValue(n, u" 12.50 "_s));
        QCOMPARE(model.toJson(true),
                 u"{\"title\":\"Owl \\\"SQL\\\"\",\"n\":12.50,\"tags\":[\"a\",\"b\"]}"_s);

        // Types: number → string keeps the text, string → number falls back to 0.
        model.setType(n, u"string"_s);
        QCOMPARE(role(n, JsonTreeModel::ValueRole), u"12.50"_s);
        model.setType(n, u"number"_s);
        QCOMPARE(role(n, JsonTreeModel::ValueRole), u"12.50"_s);
        model.setType(name, u"boolean"_s);
        QCOMPARE(role(name, JsonTreeModel::ValueRole), u"false"_s);
        model.setType(name, u"null"_s);
        // Array → object keys items by position; back again keeps the values.
        model.setType(tags, u"object"_s);
        QCOMPARE(model.toJson(true),
                 u"{\"title\":null,\"n\":12.50,\"tags\":{\"0\":\"a\",\"1\":\"b\"}}"_s);
        model.setType(tags, u"array"_s);
        QCOMPARE(model.toJson(true), u"{\"title\":null,\"n\":12.50,\"tags\":[\"a\",\"b\"]}"_s);

        // Add, move, remove; array keys follow positions.
        const QModelIndex c = model.addChild(tags, u"number"_s);
        QCOMPARE(role(c, JsonTreeModel::KeyRole), u"2"_s);
        model.move(c, -1);
        QCOMPARE(model.toJson(true), u"{\"title\":null,\"n\":12.50,\"tags\":[\"a\",0,\"b\"]}"_s);
        QCOMPARE(role(model.index(2, 0, tags), JsonTreeModel::KeyRole), u"2"_s);
        model.remove(model.index(0, 0, tags));
        QCOMPARE(role(model.index(0, 0, tags), JsonTreeModel::KeyRole), u"0"_s);
        const QModelIndex k1 = model.addChild(doc, u"object"_s);
        const QModelIndex k2 = model.addChild(doc, u"boolean"_s);
        QCOMPARE(role(k1, JsonTreeModel::KeyRole), u"key"_s);
        QCOMPARE(role(k2, JsonTreeModel::KeyRole), u"key2"_s);
        model.move(model.index(0, 0, doc), -1); // first: stays
        QCOMPARE(model.toJson(true),
                 u"{\"title\":null,\"n\":12.50,\"tags\":[0,\"b\"],\"key\":{},\"key2\":false}"_s);
        QCOMPARE(model.nodeCount(), 8);

        // The document itself can be retyped, not removed.
        model.remove(doc);
        model.setType(doc, u"array"_s);
        QCOMPARE(model.toJson(true), u"[null,12.50,[0,\"b\"],{},false]"_s);
        model.setType(doc, u"string"_s);
        QCOMPARE(model.toJson(true), u"\"\""_s);
    }
};

QTEST_GUILESS_MAIN(TestJsonTree)
#include "tst_json_tree.moc"
