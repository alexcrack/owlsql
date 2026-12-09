// SPDX-License-Identifier: GPL-3.0-or-later
#include "keybindings.h"

#include "appcontext.h"
#include "commandregistry.h"
#include "watchedfile.h"

#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QLoggingCategory>

Q_STATIC_LOGGING_CATEGORY(lcKeybindings, "owlsql.keybindings")

namespace owl::app {

namespace {
// QKeySequence does not reject garbage: unknown names parse to Qt::Key_unknown.
bool isValidSequence(const QKeySequence &sequence)
{
    if (sequence.isEmpty())
        return false;
    for (int i = 0; i < sequence.count(); ++i) {
        if (sequence[i].key() == Qt::Key_unknown)
            return false;
    }
    return !sequence.toString(QKeySequence::PortableText).isEmpty();
}
} // namespace

Keybindings::Keybindings(const QString &filePath, CommandRegistry *registry, QObject *parent)
    : QObject(parent)
    , m_registry(registry)
    , m_file(new WatchedFile(filePath, this))
{
    connect(m_file, &WatchedFile::changedExternally, this, &Keybindings::reload);
    reload();
}

Keybindings *Keybindings::create(QQmlEngine *qmlEngine, QJSEngine *jsEngine)
{
    Q_UNUSED(qmlEngine)
    Q_UNUSED(jsEngine)
    Keybindings *keybindings = AppContext::current()->keybindings();
    QJSEngine::setObjectOwnership(keybindings, QJSEngine::CppOwnership);
    return keybindings;
}

QVariantList Keybindings::commands() const
{
    QVariantList list;
    const QList<CommandRegistry::Command> commands = m_registry->commands();
    for (const CommandRegistry::Command &command : commands) {
        const QKeySequence effective = m_registry->effectiveShortcut(command.id);
        list << QVariantMap{
            {QStringLiteral("id"), command.id},
            {QStringLiteral("title"), command.title},
            {QStringLiteral("category"), command.category},
            {QStringLiteral("shortcut"), effective.toString(QKeySequence::PortableText)},
            {QStringLiteral("text"), m_registry->shortcutText(command.id)},
            {QStringLiteral("defaultText"),
             (command.defaultShortcut.isEmpty() ? command.localShortcut : command.defaultShortcut)
                 .toString(QKeySequence::NativeText)},
            {QStringLiteral("custom"), effective != command.defaultShortcut},
            // Handled by the focused view (the grid's Ctrl+Insert): not rebindable here.
            {QStringLiteral("local"), !command.localShortcut.isEmpty()},
        };
    }
    return list;
}

bool Keybindings::setShortcut(const QString &id, const QString &keys)
{
    const QKeySequence sequence(keys, QKeySequence::PortableText);
    if (!m_registry->contains(id) || (!keys.isEmpty() && !isValidSequence(sequence)))
        return false;
    return write(id, &sequence);
}

bool Keybindings::reset(const QString &id)
{
    return m_registry->contains(id) && write(id, nullptr);
}

bool Keybindings::write(const QString &id, const QKeySequence *sequence)
{
    QJsonArray entries;
    if (m_file->exists()) {
        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(m_file->read(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isArray()) {
            qCWarning(lcKeybindings) << "keybindings.json is not a JSON array; not changed";
            return false;
        }
        entries = doc.array();
    }
    for (qsizetype i = entries.size() - 1; i >= 0; --i) {
        if (entries.at(i).toObject().value(QLatin1String("command")).toString() == id)
            entries.removeAt(i);
    }
    const QKeySequence defaultShortcut = [&] {
        for (const CommandRegistry::Command &command : m_registry->commands()) {
            if (command.id == id)
                return command.defaultShortcut;
        }
        return QKeySequence();
    }();
    if (sequence && *sequence != defaultShortcut) {
        entries.append(
            QJsonObject{{QStringLiteral("command"), id},
                        {QStringLiteral("key"), sequence->toString(QKeySequence::PortableText)}});
    }
    QString error;
    if (!m_file->write(QJsonDocument(entries).toJson(QJsonDocument::Indented), &error)) {
        qCWarning(lcKeybindings).noquote() << error;
        return false;
    }
    reload();
    return true;
}

QString Keybindings::commandUsing(const QString &keys, const QString &exceptId) const
{
    const QKeySequence sequence(keys, QKeySequence::PortableText);
    if (sequence.isEmpty())
        return {};
    const QList<CommandRegistry::Command> commands = m_registry->commands();
    for (const CommandRegistry::Command &command : commands) {
        if (command.id != exceptId && m_registry->effectiveShortcut(command.id) == sequence)
            return command.id;
    }
    return {};
}

QString Keybindings::keyText(int key, int modifiers)
{
    switch (key) {
    case Qt::Key_Control:
    case Qt::Key_Shift:
    case Qt::Key_Alt:
    case Qt::Key_Meta:
    case Qt::Key_AltGr:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
    case Qt::Key_unknown:
        return {};
    default:
        break;
    }
    // Shift+Tab arrives as Backtab.
    if (key == Qt::Key_Backtab)
        key = Qt::Key_Tab;
    const auto mods = Qt::KeyboardModifiers(modifiers)
        & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier);
    return QKeySequence(QKeyCombination(mods, Qt::Key(key))).toString(QKeySequence::PortableText);
}

QString Keybindings::displayText(const QString &keys)
{
    return QKeySequence(keys, QKeySequence::PortableText).toString(QKeySequence::NativeText);
}

QUrl Keybindings::fileUrl()
{
    QString error;
    if (!m_file->exists() && !m_file->write(QByteArrayLiteral("[\n]\n"), &error))
        qCWarning(lcKeybindings).noquote() << error;
    return QUrl::fromLocalFile(m_file->path());
}

void Keybindings::reload()
{
    QStringList problems;
    m_registry->clearShortcutOverrides();

    if (m_file->exists()) {
        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(m_file->read(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isArray()) {
            problems << tr("keybindings.json must be a JSON array (%1); ignored.")
                            .arg(parseError.errorString());
        } else {
            const QJsonArray entries = doc.array();
            for (const auto &entry : entries) {
                const QString command = entry.toObject().value(QLatin1String("command")).toString();
                const QJsonValue keyValue = entry.toObject().value(QLatin1String("key"));
                if (command.isEmpty() || !keyValue.isString()) {
                    problems << tr(R"(Entries need "command" and "key" strings; one was ignored.)");
                    continue;
                }
                if (!m_registry->contains(command)) {
                    problems << tr("%1: unknown command; ignored.").arg(command);
                    continue;
                }
                const QString keyText = keyValue.toString();
                const QKeySequence sequence(keyText, QKeySequence::PortableText);
                if (!keyText.isEmpty() && !isValidSequence(sequence)) {
                    problems << tr("%1: invalid key \"%2\"; ignored.").arg(command, keyText);
                    continue;
                }
                m_registry->setShortcutOverride(command, sequence);
            }
        }
    }

    if (problems != m_problems) {
        m_problems = problems;
        for (const QString &problem : std::as_const(m_problems))
            qCWarning(lcKeybindings).noquote() << problem;
        emit problemsChanged();
    }
}

} // namespace owl::app
