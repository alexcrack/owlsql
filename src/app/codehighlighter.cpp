// SPDX-License-Identifier: GPL-3.0-or-later
#include "codehighlighter.h"

#include "editorhighlighter.h"

using namespace Qt::StringLiterals;

namespace owl::app {

CodeHighlighter::CodeHighlighter(QObject *parent)
    : QObject(parent)
    , m_highlighter(std::make_unique<EditorHighlighter>())
{ }

CodeHighlighter::~CodeHighlighter() = default;

QString CodeHighlighter::definitionFor(const QString &language)
{
    if (language == u"json")
        return u"JSON"_s;
    if (language == u"xml")
        return u"XML"_s;
    if (language == u"sql")
        return u"SQL"_s;
    if (language.startsWith(u"sql:")) // the engine's dialect, as in the SQL editor
        return EditorHighlighter::definitionForDriver(language.mid(4));
    return {};
}

void CodeHighlighter::setTextDocument(QQuickTextDocument *document)
{
    if (document == m_textDocument)
        return;
    m_textDocument = document;
    m_highlighter->setDocument(document ? document->textDocument() : nullptr);
    emit textDocumentChanged();
}

void CodeHighlighter::setLanguage(const QString &language)
{
    if (language == m_language)
        return;
    m_language = language;
    m_highlighter->setDefinitionName(definitionFor(language));
    emit languageChanged();
}

bool CodeHighlighter::isDark() const
{
    return m_highlighter->isDark();
}

void CodeHighlighter::setDark(bool dark)
{
    if (dark == m_highlighter->isDark())
        return;
    m_highlighter->setDark(dark); // re-colours
    emit darkChanged();
}

} // namespace owl::app
