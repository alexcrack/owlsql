// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QtQmlIntegration/qqmlintegration.h>

class QJSEngine;
class QQmlEngine;

namespace owl::app {

class CommandRegistry;
class WatchedFile;

// keybindings.json: shortcut overrides applied to the command registry, reloaded live.
//   [ { "command": "view.toggleBottomPanel", "key": "Ctrl+Alt+J" },
//     { "command": "view.toggleTheme", "key": "" } ]          <- "" removes the shortcut
// Keys use portable text ("Ctrl" = Cmd on macOS). The Settings dialog edits the file through
// setShortcut() / reset(), keeping the other entries (decision 223).
class Keybindings : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Keybindings)
    QML_SINGLETON

    Q_PROPERTY(QStringList problems READ problems NOTIFY problemsChanged FINAL)

public:
    Keybindings(const QString &filePath, CommandRegistry *registry, QObject *parent);

    static Keybindings *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    void reload();
    QStringList problems() const { return m_problems; }

    // Every command: [{id, title, category, shortcut (portable), text (native), defaultText,
    // custom (overridden in the file)}], in registry order.
    Q_INVOKABLE QVariantList commands() const;
    // Binds `keys` (portable text; "" = no shortcut) to the command in keybindings.json; the
    // default shortcut removes the entry. False for unknown commands, invalid keys, or a file
    // that isn't a JSON array (it is left alone).
    Q_INVOKABLE bool setShortcut(const QString &id, const QString &keys);
    Q_INVOKABLE bool reset(const QString &id);
    // The command already using `keys`, other than `exceptId`; "" if none.
    Q_INVOKABLE QString commandUsing(const QString &keys, const QString &exceptId) const;
    // Portable text of a key press (Keys.onPressed: event.key, event.modifiers); "" for a
    // modifier alone.
    Q_INVOKABLE static QString keyText(int key, int modifiers);
    // Native text of portable keys ("Ctrl+K" -> "⌘K" on macOS).
    Q_INVOKABLE static QString displayText(const QString &keys);
    // Writes an empty list if there is no file yet, so it can be opened; returns its URL.
    Q_INVOKABLE QUrl fileUrl();

signals:
    void problemsChanged();

private:
    bool write(const QString &id, const QKeySequence *sequence);

    CommandRegistry *m_registry;
    WatchedFile *m_file;
    QStringList m_problems;
};

} // namespace owl::app
