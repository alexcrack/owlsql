// SPDX-License-Identifier: GPL-3.0-or-later
#include "editorhighlighter.h"

#include <QTextBlock>
#include <QTextBlockUserData>

#include <KSyntaxHighlighting/Definition>
#include <KSyntaxHighlighting/Format>
#include <KSyntaxHighlighting/Repository>
#include <KSyntaxHighlighting/State>

using namespace Qt::StringLiterals;
namespace KSH = KSyntaxHighlighting;

namespace owl::app {

namespace {

KSH::Repository &repository()
{
    static KSH::Repository repo; // main thread only, like the editor
    return repo;
}

struct BlockState : QTextBlockUserData
{
    KSH::State state;
};

KSH::State stateOf(const QTextBlock &block)
{
    const auto *data = block.isValid() ? static_cast<BlockState *>(block.userData()) : nullptr;
    return data ? data->state : KSH::State();
}

} // namespace

EditorHighlighter::EditorHighlighter(QTextDocument *document)
{
    setTheme(repository().defaultTheme(KSH::Repository::DarkTheme));
    setDark(true);
    setDocument(document);
}

EditorHighlighter::~EditorHighlighter()
{
    QObject::disconnect(m_connection);
}

QString EditorHighlighter::definitionForDriver(const QString &driverId)
{
    if (driverId == u"postgres")
        return u"SQL (PostgreSQL)"_s;
    if (driverId == u"mysql")
        return u"SQL (MySQL)"_s;
    return u"SQL"_s;
}

void EditorHighlighter::setDocument(QTextDocument *document)
{
    if (document == m_document)
        return;
    QObject::disconnect(m_connection);
    m_document = document;
    if (m_document) {
        m_document->documentLayout(); // without a layout, edits emit no contentsChange
        m_connection = QObject::connect(m_document, &QTextDocument::contentsChange, m_document,
                                        [this](int position, int removed, int added) {
                                            contentsChange(position, removed, added);
                                        });
        rehighlight();
    }
}

void EditorHighlighter::setDefinitionName(const QString &name)
{
    const KSH::Definition def = repository().definitionForName(name);
    if (def == definition())
        return;
    setDefinition(def);
    rehighlight();
}

void EditorHighlighter::setDark(bool dark)
{
    if (dark == m_dark && !m_palette.isEmpty())
        return;
    m_dark = dark;
    using S = KSH::Theme::TextStyle;
    const auto color = [dark](const char *onDark, const char *onLight) {
        return QColor(QLatin1StringView(dark ? onDark : onLight));
    };
    const auto make = [](const QColor &c, bool bold = false, bool italic = false) {
        QTextCharFormat f;
        f.setForeground(c);
        if (bold)
            f.setFontWeight(QFont::DemiBold);
        if (italic)
            f.setFontItalic(true);
        return f;
    };
    const QTextCharFormat keyword = make(color("#7aa2f7", "#1d4ed8"), true);
    const QTextCharFormat type = make(color("#2ac3de", "#0e7490"));
    const QTextCharFormat function = make(color("#bb9af7", "#7c3aed"));
    const QTextCharFormat string = make(color("#9ece6a", "#15803d"));
    const QTextCharFormat number = make(color("#ff9e64", "#c2410c"));
    const QTextCharFormat comment = make(color("#7a7f99", "#6b7280"), false, true);
    const QTextCharFormat op = make(color("#89ddff", "#0369a1"));
    const QTextCharFormat variable = make(color("#e0af68", "#a16207"));
    const QTextCharFormat error = make(color("#f7768e", "#dc2626"));
    m_palette = {
        {S::Keyword, keyword},      {S::ControlFlow, keyword},   {S::DataType, type},
        {S::BuiltIn, function},     {S::Function, function},     {S::Extension, function},
        {S::String, string},        {S::Char, string},           {S::VerbatimString, string},
        {S::SpecialString, string}, {S::SpecialChar, string},    {S::DecVal, number},
        {S::BaseN, number},         {S::Float, number},          {S::Constant, number},
        {S::Comment, comment},      {S::Documentation, comment}, {S::CommentVar, comment},
        {S::RegionMarker, comment}, {S::Operator, op},           {S::Variable, variable},
        {S::Attribute, variable},   {S::Preprocessor, variable}, {S::Annotation, variable},
        {S::Error, error},          {S::Alert, error},           {S::Warning, error},
    };
    rehighlight();
}

QTextCharFormat EditorHighlighter::formatFor(KSH::Theme::TextStyle style) const
{
    return m_palette.value(style);
}

void EditorHighlighter::rehighlight()
{
    if (!m_document || !definition().isValid())
        return;
    highlightFrom(m_document->begin(), m_document->characterCount(), true);
}

void EditorHighlighter::contentsChange(int position, int removed, int added)
{
    Q_UNUSED(removed)
    if (m_busy || !m_document || !definition().isValid())
        return;
    highlightFrom(m_document->findBlock(position), position + added, false);
}

void EditorHighlighter::highlightFrom(QTextBlock block, int until, bool force)
{
    if (!block.isValid())
        return;
    m_busy = true;
    m_lastPassBlocks = 0;
    const int from = block.position();
    int to = from;
    KSH::State state = stateOf(block.previous());
    for (; block.isValid(); block = block.next()) {
        m_ranges.clear();
        state = highlightLine(block.text(), state);
        applyRanges(block);
        ++m_lastPassBlocks;
        auto *data = static_cast<BlockState *>(block.userData());
        const bool same = data && data->state == state;
        if (!data) {
            data = new BlockState;
            block.setUserData(data); // the block owns it
        }
        data->state = state;
        to = block.position() + block.length();
        if (!force && same && to > until)
            break;
    }
    m_document->markContentsDirty(from, qMin(to, m_document->characterCount()) - from);
    m_busy = false;
}

// Like QSyntaxHighlighter: formats shift past an input method's preedit text, whose own formats
// (underline…) stay.
void EditorHighlighter::applyRanges(const QTextBlock &block)
{
    QTextLayout *layout = block.layout();
    if (!layout)
        return;
    const int preeditStart = layout->preeditAreaPosition();
    const qsizetype preeditLength = layout->preeditAreaText().size();
    if (preeditLength > 0) {
        for (QTextLayout::FormatRange &r : m_ranges) {
            if (r.start >= preeditStart)
                r.start += static_cast<int>(preeditLength);
            else if (r.start + r.length >= preeditStart)
                r.length += static_cast<int>(preeditLength);
        }
        for (const QTextLayout::FormatRange &r : layout->formats()) {
            if (r.start >= preeditStart && r.start + r.length <= preeditStart + preeditLength)
                m_ranges.append(r);
        }
    }
    layout->setFormats(m_ranges);
}

void EditorHighlighter::applyFormat(int offset, int length, const KSH::Format &format)
{
    if (length <= 0)
        return;
    const QTextCharFormat f = formatFor(format.textStyle());
    if (!f.isValid() || f.properties().isEmpty())
        return;
    m_ranges.append({.start = offset, .length = length, .format = f});
}

} // namespace owl::app
