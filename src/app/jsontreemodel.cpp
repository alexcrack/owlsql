// SPDX-License-Identifier: GPL-3.0-or-later
#include "jsontreemodel.h"

#include <QRegularExpression>

#include <algorithm>
#include <optional>
#include <utility>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

using Node = JsonTreeModel::Node;
using Type = JsonTreeModel::Type;

QString typeName(Type type)
{
    switch (type) {
    case Type::Null:
        return u"null"_s;
    case Type::Boolean:
        return u"boolean"_s;
    case Type::Number:
        return u"number"_s;
    case Type::String:
        return u"string"_s;
    case Type::Array:
        return u"array"_s;
    case Type::Object:
        return u"object"_s;
    }
    return {};
}

std::optional<Type> typeFromName(const QString &name)
{
    for (const Type t :
         {Type::Null, Type::Boolean, Type::Number, Type::String, Type::Array, Type::Object}) {
        if (typeName(t) == name)
            return t;
    }
    return std::nullopt;
}

// A recursive-descent JSON parser (RFC 8259) that keeps member order and number text.
class Parser
{
public:
    explicit Parser(QStringView text)
        : m_text(text)
    { }

    std::unique_ptr<Node> parseDocument()
    {
        skipSpace();
        auto node = parseValue(0);
        if (!node)
            return nullptr;
        skipSpace();
        if (m_pos < m_text.size()) {
            fail(u"Unexpected text after the value"_s);
            return nullptr;
        }
        return node;
    }

    QString error() const { return m_error; }

private:
    static constexpr int maxDepth = 512;

    void fail(const QString &what)
    {
        if (!m_error.isEmpty())
            return;
        int line = 1;
        int column = 1;
        for (qsizetype i = 0; i < m_pos && i < m_text.size(); ++i) {
            if (m_text.at(i) == u'\n') {
                ++line;
                column = 1;
            } else {
                ++column;
            }
        }
        m_error = JsonTreeModel::tr("%1 at line %2, column %3").arg(what).arg(line).arg(column);
    }

    void skipSpace()
    {
        while (m_pos < m_text.size()) {
            const QChar c = m_text.at(m_pos);
            if (c != u' ' && c != u'\t' && c != u'\n' && c != u'\r')
                break;
            ++m_pos;
        }
    }

    bool literal(QStringView word)
    {
        if (m_text.mid(m_pos).startsWith(word)) {
            m_pos += word.size();
            return true;
        }
        return false;
    }

    std::unique_ptr<Node> parseValue(int depth)
    {
        if (depth > maxDepth) {
            fail(u"Nested too deeply"_s);
            return nullptr;
        }
        if (m_pos >= m_text.size()) {
            fail(u"Unexpected end"_s);
            return nullptr;
        }
        auto node = std::make_unique<Node>();
        const QChar c = m_text.at(m_pos);
        if (c == u'{')
            return parseContainer(std::move(node), Type::Object, depth);
        if (c == u'[')
            return parseContainer(std::move(node), Type::Array, depth);
        if (c == u'"') {
            node->type = Type::String;
            std::optional<QString> s = parseString();
            if (!s)
                return nullptr;
            node->value = *s;
            return node;
        }
        if (literal(u"true") || literal(u"false")) {
            node->type = Type::Boolean;
            node->value = c == u't' ? u"true"_s : u"false"_s;
            return node;
        }
        if (literal(u"null"))
            return node;
        const qsizetype start = m_pos;
        while (m_pos < m_text.size()) {
            const QChar d = m_text.at(m_pos);
            if (!(d.isDigit() || d == u'-' || d == u'+' || d == u'.' || d == u'e' || d == u'E'))
                break;
            ++m_pos;
        }
        const QString number = m_text.mid(start, m_pos - start).toString();
        if (number.isEmpty() || !JsonTreeModel::isNumber(number)) {
            m_pos = start;
            fail(number.isEmpty() ? u"Unexpected character"_s : u"Not a JSON number"_s);
            return nullptr;
        }
        node->type = Type::Number;
        node->value = number;
        return node;
    }

    std::unique_ptr<Node> parseContainer(std::unique_ptr<Node> node, Type type, int depth)
    {
        node->type = type;
        const QChar close = type == Type::Object ? u'}' : u']';
        ++m_pos; // { or [
        skipSpace();
        if (m_pos < m_text.size() && m_text.at(m_pos) == close) {
            ++m_pos;
            return node;
        }
        while (true) {
            skipSpace();
            QString key;
            if (type == Type::Object) {
                if (m_pos >= m_text.size() || m_text.at(m_pos) != u'"') {
                    fail(u"Expected a key in quotes"_s);
                    return nullptr;
                }
                std::optional<QString> k = parseString();
                if (!k)
                    return nullptr;
                key = *k;
                skipSpace();
                if (m_pos >= m_text.size() || m_text.at(m_pos) != u':') {
                    fail(u"Expected ':'"_s);
                    return nullptr;
                }
                ++m_pos;
                skipSpace();
            } else {
                key = QString::number(node->children.size());
            }
            std::unique_ptr<Node> child = parseValue(depth + 1);
            if (!child)
                return nullptr;
            child->key = key;
            child->parent = node.get();
            node->children.push_back(std::move(child));
            skipSpace();
            if (m_pos < m_text.size() && m_text.at(m_pos) == u',') {
                ++m_pos;
                continue;
            }
            if (m_pos < m_text.size() && m_text.at(m_pos) == close) {
                ++m_pos;
                return node;
            }
            fail(type == Type::Object ? u"Expected ',' or '}'"_s : u"Expected ',' or ']'"_s);
            return nullptr;
        }
    }

    std::optional<QString> parseString()
    {
        ++m_pos; // "
        QString out;
        while (m_pos < m_text.size()) {
            const QChar c = m_text.at(m_pos++);
            if (c == u'"')
                return out;
            if (c.unicode() < 0x20) {
                --m_pos;
                fail(u"Control character in a string"_s);
                return std::nullopt;
            }
            if (c != u'\\') {
                out += c;
                continue;
            }
            if (m_pos >= m_text.size())
                break;
            const QChar e = m_text.at(m_pos++);
            switch (e.unicode()) {
            case u'"':
            case u'\\':
            case u'/':
                out += e;
                break;
            case u'b':
                out += u'\b';
                break;
            case u'f':
                out += u'\f';
                break;
            case u'n':
                out += u'\n';
                break;
            case u'r':
                out += u'\r';
                break;
            case u't':
                out += u'\t';
                break;
            case u'u': {
                bool ok = false;
                const uint code = m_text.mid(m_pos, 4).toUInt(&ok, 16);
                if (!ok || m_text.mid(m_pos, 4).size() != 4) {
                    fail(u"Bad \\u escape"_s);
                    return std::nullopt;
                }
                m_pos += 4;
                out += QChar(static_cast<char16_t>(code)); // surrogate pairs come as two
                break;
            }
            default:
                --m_pos;
                fail(u"Bad escape"_s);
                return std::nullopt;
            }
        }
        fail(u"Unterminated string"_s);
        return std::nullopt;
    }

    QStringView m_text;
    qsizetype m_pos = 0;
    QString m_error;
};

QString quoted(const QString &s)
{
    QString out;
    out.reserve(s.size() + 2);
    out += u'"';
    for (const QChar c : s) {
        switch (c.unicode()) {
        case u'"':
            out += u"\\\""_s;
            break;
        case u'\\':
            out += u"\\\\"_s;
            break;
        case u'\n':
            out += u"\\n"_s;
            break;
        case u'\r':
            out += u"\\r"_s;
            break;
        case u'\t':
            out += u"\\t"_s;
            break;
        case u'\b':
            out += u"\\b"_s;
            break;
        case u'\f':
            out += u"\\f"_s;
            break;
        default:
            if (c.unicode() < 0x20)
                out += u"\\u%1"_s.arg(static_cast<uint>(c.unicode()), 4, 16, u'0');
            else
                out += c;
        }
    }
    out += u'"';
    return out;
}

void write(const Node &node, bool compact, int depth, QString &out)
{
    switch (node.type) {
    case Type::Null:
        out += u"null"_s;
        return;
    case Type::Boolean:
    case Type::Number:
        out += node.value;
        return;
    case Type::String:
        out += quoted(node.value);
        return;
    case Type::Array:
    case Type::Object:
        break;
    }
    const bool object = node.type == Type::Object;
    out += object ? u'{' : u'[';
    if (node.children.empty()) {
        out += object ? u'}' : u']';
        return;
    }
    const auto indent = [&out, compact](int level) {
        if (!compact) {
            out += u'\n';
            out += QString(static_cast<qsizetype>(level) * 2, u' ');
        }
    };
    for (std::size_t i = 0; i < node.children.size(); ++i) {
        const Node &child = *node.children.at(i);
        indent(depth + 1);
        if (object) {
            out += quoted(child.key);
            out += compact ? u":"_s : u": "_s;
        }
        write(child, compact, depth + 1, out);
        if (i + 1 < node.children.size())
            out += u',';
    }
    indent(depth);
    out += object ? u'}' : u']';
}

int countNodes(const Node &node)
{
    int n = 1;
    for (const auto &child : node.children)
        n += countNodes(*child);
    return n;
}

} // namespace

JsonTreeModel::JsonTreeModel(QObject *parent)
    : QAbstractItemModel(parent)
    , m_root(std::make_unique<Node>())
{
    m_root->type = Type::Array;
    auto document = std::make_unique<Node>();
    document->parent = m_root.get();
    m_root->children.push_back(std::move(document));
}

JsonTreeModel::~JsonTreeModel() = default;

bool JsonTreeModel::isNumber(const QString &text)
{
    static const QRegularExpression number(uR"(^-?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?$)"_s);
    return number.match(text).hasMatch();
}

bool JsonTreeModel::load(const QString &text)
{
    Parser parser(text);
    std::unique_ptr<Node> document = parser.parseDocument();
    if (!document) {
        setError(parser.error());
        return false;
    }
    beginResetModel();
    document->parent = m_root.get();
    m_root->children.clear();
    m_root->children.push_back(std::move(document));
    endResetModel();
    setError({});
    if (m_modified) {
        m_modified = false;
        emit modifiedChanged();
    }
    emit structureChanged();
    return true;
}

QString JsonTreeModel::toJson(bool compact) const
{
    QString out;
    write(*m_root->children.front(), compact, 0, out);
    return out;
}

int JsonTreeModel::nodeCount() const
{
    return countNodes(*m_root->children.front());
}

JsonTreeModel::Node *JsonTreeModel::nodeOf(const QModelIndex &index) const
{
    return index.isValid() ? static_cast<Node *>(index.internalPointer()) : nullptr;
}

int JsonTreeModel::rowOf(const Node *node) const
{
    if (!node->parent)
        return 0;
    const auto &siblings = node->parent->children;
    for (std::size_t i = 0; i < siblings.size(); ++i) {
        if (siblings.at(i).get() == node)
            return static_cast<int>(i);
    }
    return -1;
}

QModelIndex JsonTreeModel::indexOf(const Node *node) const
{
    if (!node || node == m_root.get())
        return {};
    return createIndex(rowOf(node), 0, const_cast<Node *>(node));
}

QModelIndex JsonTreeModel::index(int row, int column, const QModelIndex &parent) const
{
    const Node *p = parent.isValid() ? nodeOf(parent) : m_root.get();
    if (!p || column != 0 || row < 0 || std::cmp_greater_equal(row, p->children.size()))
        return {};
    return createIndex(row, 0, p->children.at(static_cast<std::size_t>(row)).get());
}

QModelIndex JsonTreeModel::parent(const QModelIndex &child) const
{
    const Node *node = nodeOf(child);
    return node ? indexOf(node->parent) : QModelIndex();
}

int JsonTreeModel::rowCount(const QModelIndex &parent) const
{
    const Node *p = parent.isValid() ? nodeOf(parent) : m_root.get();
    return p ? static_cast<int>(p->children.size()) : 0;
}

int JsonTreeModel::columnCount(const QModelIndex & /*parent*/) const
{
    return 1;
}

QVariant JsonTreeModel::data(const QModelIndex &index, int role) const
{
    const Node *node = nodeOf(index);
    if (!node)
        return {};
    const bool isDocument = node->parent == m_root.get();
    switch (role) {
    case Qt::DisplayRole:
    case KeyRole:
        return isDocument ? QString() : node->key;
    case TypeRole:
        return typeName(node->type);
    case ValueRole:
        return node->value;
    case CountRole:
        return static_cast<int>(node->children.size());
    case KeyEditableRole:
        return !isDocument && node->parent->type == Type::Object;
    case RemovableRole:
        return !isDocument;
    default:
        return {};
    }
}

QHash<int, QByteArray> JsonTreeModel::roleNames() const
{
    return {{Qt::DisplayRole, "display"}, {KeyRole, "key"},     {TypeRole, "type"},
            {ValueRole, "value"},         {CountRole, "count"}, {KeyEditableRole, "keyEditable"},
            {RemovableRole, "removable"}};
}

void JsonTreeModel::setModified()
{
    if (!m_modified) {
        m_modified = true;
        emit modifiedChanged();
    }
}

void JsonTreeModel::setError(const QString &error)
{
    if (error != m_error) {
        m_error = error;
        emit errorChanged();
    }
}

QString JsonTreeModel::uniqueKey(const Node *object, const QString &base) const
{
    const auto taken = [object](const QString &key) {
        return std::ranges::any_of(object->children,
                                   [&key](const auto &c) { return c->key == key; });
    };
    if (!taken(base))
        return base;
    for (int n = 2;; ++n) {
        const QString key = base + QString::number(n);
        if (!taken(key))
            return key;
    }
}

void JsonTreeModel::renumber(Node *array)
{
    for (std::size_t i = 0; i < array->children.size(); ++i)
        array->children.at(i)->key = QString::number(i);
    if (!array->children.empty()) {
        emit dataChanged(indexOf(array->children.front().get()),
                         indexOf(array->children.back().get()), {KeyRole, Qt::DisplayRole});
    }
}

bool JsonTreeModel::setKey(const QModelIndex &index, const QString &key)
{
    Node *node = nodeOf(index);
    if (!node || !data(index, KeyEditableRole).toBool())
        return false;
    if (node->key == key)
        return true;
    node->key = key;
    emit dataChanged(index, index, {KeyRole, Qt::DisplayRole});
    setModified();
    return true;
}

bool JsonTreeModel::setValue(const QModelIndex &index, const QString &value)
{
    Node *node = nodeOf(index);
    if (!node)
        return false;
    switch (node->type) {
    case Type::Number:
        if (!isNumber(value.trimmed()))
            return false;
        break;
    case Type::Boolean:
        if (value != u"true" && value != u"false")
            return false;
        break;
    case Type::String:
        break;
    default:
        return false;
    }
    const QString v = node->type == Type::Number ? value.trimmed() : value;
    if (node->value == v)
        return true;
    node->value = v;
    emit dataChanged(index, index, {ValueRole});
    setModified();
    return true;
}

void JsonTreeModel::setType(const QModelIndex &index, const QString &typeText)
{
    Node *node = nodeOf(index);
    const std::optional<Type> type = typeFromName(typeText);
    if (!node || !type || *type == node->type)
        return;
    const Type from = node->type;
    const Type to = *type;
    const bool containers = (from == Type::Array || from == Type::Object)
        && (to == Type::Array || to == Type::Object);
    if (!containers && !node->children.empty()) {
        beginRemoveRows(index, 0, static_cast<int>(node->children.size()) - 1);
        node->children.clear();
        endRemoveRows();
    }
    QString value;
    switch (to) {
    case Type::String:
        value = from == Type::Number || from == Type::Boolean ? node->value : QString();
        break;
    case Type::Number:
        value = isNumber(node->value.trimmed()) ? node->value.trimmed() : u"0"_s;
        break;
    case Type::Boolean:
        value = node->value == u"true" || (from == Type::Number && node->value != u"0")
            ? u"true"_s
            : u"false"_s;
        break;
    default:
        break;
    }
    node->type = to;
    node->value = value;
    if (to == Type::Array)
        renumber(node); // an object's members become items
    emit dataChanged(index, index, {TypeRole, ValueRole, CountRole});
    setModified();
    emit structureChanged();
}

QModelIndex JsonTreeModel::addChild(const QModelIndex &parentIndex, const QString &typeText)
{
    Node *parent = nodeOf(parentIndex);
    if (!parent || (parent->type != Type::Object && parent->type != Type::Array))
        return {};
    auto child = std::make_unique<Node>();
    child->type = typeFromName(typeText).value_or(Type::String);
    if (child->type == Type::Number)
        child->value = u"0"_s;
    else if (child->type == Type::Boolean)
        child->value = u"false"_s;
    child->parent = parent;
    child->key = parent->type == Type::Object ? uniqueKey(parent, u"key"_s)
                                              : QString::number(parent->children.size());
    const int row = static_cast<int>(parent->children.size());
    beginInsertRows(parentIndex, row, row);
    parent->children.push_back(std::move(child));
    endInsertRows();
    emit dataChanged(parentIndex, parentIndex, {CountRole});
    setModified();
    emit structureChanged();
    return index(row, 0, parentIndex);
}

void JsonTreeModel::remove(const QModelIndex &index)
{
    Node *node = nodeOf(index);
    if (!node || node->parent == m_root.get())
        return;
    Node *parent = node->parent;
    const QModelIndex parentIndex = index.parent();
    const int row = index.row();
    beginRemoveRows(parentIndex, row, row);
    parent->children.erase(parent->children.begin() + row);
    endRemoveRows();
    if (parent->type == Type::Array)
        renumber(parent);
    emit dataChanged(parentIndex, parentIndex, {CountRole});
    setModified();
    emit structureChanged();
}

void JsonTreeModel::move(const QModelIndex &index, int delta)
{
    Node *node = nodeOf(index);
    if (!node || node->parent == m_root.get() || (delta != 1 && delta != -1))
        return;
    Node *parent = node->parent;
    const int from = index.row();
    const int to = from + delta;
    if (to < 0 || std::cmp_greater_equal(to, parent->children.size()))
        return;
    const QModelIndex parentIndex = index.parent();
    // beginMoveRows wants the destination row as it is before the move.
    if (!beginMoveRows(parentIndex, from, from, parentIndex, delta > 0 ? to + 1 : to))
        return;
    std::swap(parent->children.at(static_cast<std::size_t>(from)),
              parent->children.at(static_cast<std::size_t>(to)));
    endMoveRows();
    if (parent->type == Type::Array)
        renumber(parent);
    setModified();
}

} // namespace owl::app
