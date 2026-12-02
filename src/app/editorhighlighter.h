// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QHash>
#include <QPointer>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QTextLayout>

#include <KSyntaxHighlighting/AbstractHighlighter>
#include <KSyntaxHighlighting/Theme>

namespace owl::app {

// Syntax highlighting for the SQL editor (specs/sql-editor.md §2, decision 130):
// KSyntaxHighlighting tokenizes each line, the formats go straight onto the blocks' layouts, and
// the touched range is marked dirty once per pass — QSyntaxHighlighter marks every block
// separately, which relayouts everything below it each time. Each block keeps its end-of-line
// state, so an edit re-tokenizes from the changed block until the state matches again. Colours come
// from our own palette by KSyntaxHighlighting text style (decision 186), not from a
// KSyntaxHighlighting theme.
class EditorHighlighter : public KSyntaxHighlighting::AbstractHighlighter
{
public:
    explicit EditorHighlighter(QTextDocument *document = nullptr);
    ~EditorHighlighter() override;
    EditorHighlighter(const EditorHighlighter &) = delete;
    EditorHighlighter &operator=(const EditorHighlighter &) = delete;

    void setDocument(QTextDocument *document);
    QTextDocument *document() const { return m_document; }
    // A KSyntaxHighlighting definition name ("SQL (PostgreSQL)", "SQL (MySQL)", "SQL").
    void setDefinitionName(const QString &name);
    void setDark(bool dark);
    bool isDark() const { return m_dark; }

    // Re-tokenizes the whole document (after a definition or palette change).
    void rehighlight();
    // Blocks highlighted by the last pass (for tests).
    int lastPassBlocks() const { return m_lastPassBlocks; }

    // The definition for an OwlSql driver id: postgres, mysql, anything else → "SQL".
    static QString definitionForDriver(const QString &driverId);

protected:
    void applyFormat(int offset, int length, const KSyntaxHighlighting::Format &format) override;

private:
    void contentsChange(int position, int removed, int added);
    // Highlights from `block` on; stops once past `until` and a block ends in its old state.
    void highlightFrom(QTextBlock block, int until, bool force);
    void applyRanges(const QTextBlock &block);
    QTextCharFormat formatFor(KSyntaxHighlighting::Theme::TextStyle style) const;

    QPointer<QTextDocument> m_document;
    QMetaObject::Connection m_connection;
    bool m_dark = true;
    bool m_busy = false;
    int m_lastPassBlocks = 0;
    QList<QTextLayout::FormatRange> m_ranges;
    QHash<int, QTextCharFormat> m_palette;
};

} // namespace owl::app
