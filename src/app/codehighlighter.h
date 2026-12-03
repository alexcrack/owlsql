// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QQuickTextDocument>

#include <memory>

namespace owl::app {

class EditorHighlighter;

// Syntax colours for a plain TextArea (the grid's value editor): the SQL editor's highlighter
// and palette over another language. CodeHighlighter { textDocument: area.textDocument;
// language: "json"; dark: Theme.dark }
class CodeHighlighter : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QQuickTextDocument *textDocument READ textDocument WRITE setTextDocument NOTIFY
                   textDocumentChanged FINAL)
    // "json", "xml", "sql"; anything else: no colours.
    Q_PROPERTY(QString language READ language WRITE setLanguage NOTIFY languageChanged FINAL)
    Q_PROPERTY(bool dark READ isDark WRITE setDark NOTIFY darkChanged FINAL)

public:
    explicit CodeHighlighter(QObject *parent = nullptr);
    ~CodeHighlighter() override;
    CodeHighlighter(const CodeHighlighter &) = delete;
    CodeHighlighter &operator=(const CodeHighlighter &) = delete;

    QQuickTextDocument *textDocument() const { return m_textDocument; }
    void setTextDocument(QQuickTextDocument *document);
    QString language() const { return m_language; }
    void setLanguage(const QString &language);
    bool isDark() const;
    void setDark(bool dark);

    // The KSyntaxHighlighting definition for a language name; empty for none.
    static QString definitionFor(const QString &language);

signals:
    void textDocumentChanged();
    void languageChanged();
    void darkChanged();

private:
    QPointer<QQuickTextDocument> m_textDocument;
    QString m_language;
    std::unique_ptr<EditorHighlighter> m_highlighter;
};

} // namespace owl::app
