// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonObject>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QStringList>
#include <QUrl>
#include <QVariant>
#include <QtQmlIntegration/qqmlintegration.h>

#include <optional>

class QJSEngine;
class QQmlEngine;

namespace owl::app {

class WatchedFile;

// User preferences in a human-editable settings.json (docs/specs/app-store.md §5).
// Defaults are compiled in (schema()); the file holds only non-default values. Unknown keys are
// kept, invalid values fall back to defaults and are reported in problems, edits apply live.
// QML: Settings.value("theme.mode"); Settings.setValue("theme.mode", "dark")
class Settings : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Settings)
    QML_SINGLETON

    Q_PROPERTY(QStringList problems READ problems NOTIFY problemsChanged FINAL)
    Q_PROPERTY(QString filePath READ filePath CONSTANT FINAL)

public:
    struct Key
    {
        QString name;
        // Bool, Int, QString, or QVariantMap: an object of colors ("#rrggbb", "#aarrggbb" or a
        // color name) keyed by `allowed` names — every entry must be valid
        QMetaType::Type type = QMetaType::UnknownType;
        QVariant defaultValue;
        QStringList allowed; // strings: allowed values; color maps: allowed keys (empty = any)
        QString description;
        // The Settings dialog (decision 223): a short title, the page, the names of `allowed`
        // strings, and the range of numbers.
        QString label;
        QString section; // appearance, editor, grid, history
        QStringList choiceLabels;
        int minimum = 0;
        int maximum = 0; // minimum == maximum: no range
    };

    Settings(const QString &filePath, QObject *parent);
    ~Settings() override;

    static Settings *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);
    static QList<Key> schema();

    Q_INVOKABLE QVariant value(const QString &key) const;
    // Validates and saves; returns false (and changes nothing) for unknown keys/invalid values.
    Q_INVOKABLE bool setValue(const QString &key, const QVariant &value);
    Q_INVOKABLE void reset(const QString &key);
    Q_INVOKABLE bool isDefault(const QString &key) const;
    // The schema for the Settings dialog: [{name, label, section, description, type ("bool",
    // "int", "choice", "string", "colors"), choices: [{value, label}], defaultValue, minimum,
    // maximum}], in schema order.
    Q_INVOKABLE QVariantList keys() const;
    // Writes the file if there is none yet, so it can be opened in an editor; returns its URL.
    Q_INVOKABLE QUrl fileUrl();

    QStringList problems() const { return m_problems; }
    QString filePath() const;
    void reload();
    // A key added after startup (a feature plugin's setting, docs/specs/plugins.md §3.3); its
    // value is read from the file at once. False for a name that exists or a default whose type
    // isn't the key's.
    bool addKey(const Key &key);

signals:
    void valueChanged(const QString &key, const QVariant &value);
    void problemsChanged();

private:
    const Key *findKey(const QString &name) const;
    std::optional<QVariant> validate(const Key &key, const QJsonValue &value) const;
    void save();

    QList<Key> m_schema;
    WatchedFile *m_file;
    QJsonObject m_raw; // file contents (unknown keys preserved)
    QHash<QString, QVariant> m_values; // effective values for every schema key
    QStringList m_problems;
};

} // namespace owl::app
