// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractItemModel>
#include <QQmlEngine>

#include <memory>
#include <vector>

namespace owl::app {

// The JSON editor's constructor mode (decision 022, design-system.md §8.5): a JSON document as a
// tree whose nodes are added, removed, renamed, retyped and reordered. Parsed and written by its
// own code, so object keys keep their order and numbers keep their exact digits (QJsonDocument
// sorts keys and turns numbers into doubles: 9007199254740993 would change).
//
// One top-level row: the document itself. Roles: key (object member name; array items show
// their index), type (object, array, string, number, boolean, null), value (string content,
// number text, "true" / "false"), count (children), keyEditable (inside an object),
// removable (not the document).
class JsonTreeModel : public QAbstractItemModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(bool modified READ isModified NOTIFY modifiedChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)
    Q_PROPERTY(int nodeCount READ nodeCount NOTIFY structureChanged FINAL)

public:
    enum Role : quint16 {
        KeyRole = Qt::UserRole + 1,
        TypeRole,
        ValueRole,
        CountRole,
        KeyEditableRole,
        RemovableRole,
    };
    Q_ENUM(Role)

    explicit JsonTreeModel(QObject *parent = nullptr);
    ~JsonTreeModel() override;
    JsonTreeModel(const JsonTreeModel &) = delete;
    JsonTreeModel &operator=(const JsonTreeModel &) = delete;

    // Replaces the document; false (and `error` set, the old document kept) when `text` is
    // not JSON. Clears `modified`.
    Q_INVOKABLE bool load(const QString &text);
    // The document as text: 2-space indented, or compact.
    Q_INVOKABLE QString toJson(bool compact = false) const;

    Q_INVOKABLE bool setKey(const QModelIndex &index, const QString &key);
    // String content, number text (must be a JSON number) or true / false.
    Q_INVOKABLE bool setValue(const QModelIndex &index, const QString &value);
    // Changes the type, converting what it can: numbers and booleans to strings and back,
    // an array to an object keyed "0", "1"… and back.
    Q_INVOKABLE void setType(const QModelIndex &index, const QString &type);
    // A new last child of an object ("key", "key2"…) or array, of `type`; its index.
    Q_INVOKABLE QModelIndex addChild(const QModelIndex &parent,
                                     const QString &type = QStringLiteral("string"));
    Q_INVOKABLE void remove(const QModelIndex &index);
    // Moves a node one place among its siblings: `delta` −1 up, +1 down.
    Q_INVOKABLE void move(const QModelIndex &index, int delta);
    // A JSON number: -?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?
    Q_INVOKABLE static bool isNumber(const QString &text);

    bool isModified() const { return m_modified; }
    QString error() const { return m_error; }
    int nodeCount() const;

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    enum class Type : quint8 { Null, Boolean, Number, String, Array, Object };
    struct Node
    {
        QString key;
        Type type = Type::Null;
        QString value;
        Node *parent = nullptr;
        std::vector<std::unique_ptr<Node>> children;
    };

signals:
    void modifiedChanged();
    void errorChanged();
    void structureChanged();

private:
    Node *nodeOf(const QModelIndex &index) const;
    QModelIndex indexOf(const Node *node) const;
    int rowOf(const Node *node) const;
    void setModified();
    void setError(const QString &error);
    QString uniqueKey(const Node *object, const QString &base) const;
    void renumber(Node *array); // array items' keys are their positions

    std::unique_ptr<Node> m_root; // invisible; its one child is the document
    bool m_modified = false;
    QString m_error;
};

} // namespace owl::app
