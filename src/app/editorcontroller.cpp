// SPDX-License-Identifier: GPL-3.0-or-later
#include "editorcontroller.h"

#include "appcontext.h"
#include "editorhighlighter.h"
#include "owl/core/driver.h"
#include "owl/core/driverregistry.h"

#include <QCoreApplication>
#include <QRegularExpression>
#include <QTextBlock>
#include <QThreadPool>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr int indexDelayMs = 150; // sql-editor.md §1: the index follows edits, debounced

bool hasBlankLine(QStringView text)
{
    static const QRegularExpression blank(u"\\n[ \\t\\r]*\\n"_s);
    return blank.matchView(text).hasMatch();
}

} // namespace

EditorController::EditorController(QObject *parent)
    : QObject(parent)
    , m_highlighter(std::make_unique<EditorHighlighter>())
{
    m_indexTimer.setSingleShot(true);
    m_indexTimer.setInterval(indexDelayMs);
    connect(&m_indexTimer, &QTimer::timeout, this, &EditorController::reindexInBackground);
}

EditorController::~EditorController()
{
    QObject::disconnect(m_connection);
}

void EditorController::setTextDocument(QQuickTextDocument *document)
{
    if (document == m_textDocument)
        return;
    m_textDocument = document;
    setDocument(document ? document->textDocument() : nullptr);
    emit textDocumentChanged();
}

void EditorController::setDocument(QTextDocument *document)
{
    QObject::disconnect(m_connection);
    m_document = document;
    m_highlighter->setDocument(document);
    if (m_document)
        m_connection = connect(m_document, &QTextDocument::contentsChanged, this,
                               &EditorController::contentsChanged);
    m_stale = true;
    reindex();
    updateCurrent();
}

void EditorController::setDriverId(const QString &id)
{
    if (id == m_driverId)
        return;
    m_driverId = id;
    m_highlighter->setDefinitionName(EditorHighlighter::definitionForDriver(id));
    m_stale = true;
    reindex();
    updateCurrent();
    emit driverIdChanged();
}

void EditorController::setDialect(const IDialect *dialect)
{
    m_dialect = dialect;
    m_stale = true;
    reindex();
    updateCurrent();
}

const IDialect *EditorController::dialect() const
{
    if (m_dialect)
        return m_dialect;
    AppContext *context = AppContext::current();
    IDriver *driver
        = context && context->drivers() ? context->drivers()->driver(m_driverId) : nullptr;
    return driver ? &driver->dialect() : nullptr;
}

bool EditorController::isDark() const
{
    return m_highlighter->isDark();
}

void EditorController::setDark(bool dark)
{
    if (dark == isDark())
        return;
    m_highlighter->setDark(dark);
    emit darkChanged();
}

void EditorController::setCursorPosition(int position)
{
    if (position == m_cursor)
        return;
    m_cursor = position;
    updateCurrent();
    emit cursorPositionChanged();
}

int EditorController::statementCount() const
{
    return static_cast<int>(m_spans.size());
}

void EditorController::contentsChanged()
{
    m_stale = true;
    m_indexTimer.start();
}

void EditorController::reindex()
{
    if (!m_stale)
        return;
    ++m_generation; // a background index still running is outdated now
    const QString text = m_document ? m_document->toPlainText() : QString();
    const IDialect *d = dialect();
    applyIndex(text, d ? d->split(text) : QList<StatementSpan>(),
               m_document ? m_document->revision() : 0);
}

// Splitting 2 MB takes ~0.3 s (M1.12a), too long for the UI thread while typing (sql-editor.md
// §9: < 100 ms). Dialects are stateless, so split() runs on the thread pool.
void EditorController::reindexInBackground()
{
    if (!m_stale)
        return;
    const IDialect *d = dialect();
    if (!d) {
        reindex();
        updateCurrent();
        return;
    }
    const quint64 generation = ++m_generation;
    const int revision = m_document ? m_document->revision() : 0;
    QPointer<EditorController> self(this);
    QThreadPool::globalInstance()->start(
        [self, d, generation, revision, text = m_document ? m_document->toPlainText() : QString()] {
            QList<StatementSpan> spans = d->split(text);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, generation, revision, text, spans = std::move(spans)] {
                    if (!self || self->m_generation != generation)
                        return;
                    self->applyIndex(text, spans, revision);
                    self->updateCurrent();
                },
                Qt::QueuedConnection);
        });
}

void EditorController::applyIndex(const QString &text, const QList<StatementSpan> &spans,
                                  int revision)
{
    const qsizetype before = m_spans.size();
    m_text = text;
    m_spans = spans;
    // Edits after the snapshot leave it stale: their timer asks again.
    m_stale = m_document && m_document->revision() != revision;
    if (m_spans.size() != before)
        emit statementsChanged();
}

int EditorController::statementIndexAt(int position) const
{
    const qsizetype count = m_spans.size();
    for (qsizetype i = 0; i < count; ++i) {
        const StatementSpan &s = m_spans.at(i);
        if (position < s.start) {
            // In the gap before statement i: the previous or this one, without a blank line.
            if (i > 0) {
                const StatementSpan &prev = m_spans.at(i - 1);
                const qsizetype end = prev.start + prev.length;
                if (!hasBlankLine(QStringView(m_text).mid(end, position - end)))
                    return static_cast<int>(i - 1);
            }
            if (!hasBlankLine(QStringView(m_text).mid(position, s.start - position)))
                return static_cast<int>(i);
            return -1;
        }
        if (position <= s.start + s.length)
            return static_cast<int>(i);
    }
    if (count > 0) {
        const StatementSpan &last = m_spans.constLast();
        const qsizetype end = last.start + last.length;
        if (position >= end && !hasBlankLine(QStringView(m_text).mid(end, position - end)))
            return static_cast<int>(count - 1);
    }
    return -1;
}

void EditorController::updateCurrent()
{
    const int index = m_stale ? -1 : statementIndexAt(m_cursor);
    StatementSpan current
        = index >= 0 ? m_spans.at(index) : StatementSpan{.start = -1, .length = 0};
    if (m_stale && m_current.start >= 0)
        current = m_current; // keep the tint while typing; it moves when the index catches up
    if (current == m_current)
        return;
    m_current = current;
    emit currentStatementChanged();
}

QVariantList EditorController::statementsFor(const QString &scope, int selectionStart,
                                             int selectionEnd)
{
    reindex();
    updateCurrent();
    QVariantList out;
    const auto add = [&](qsizetype start, qsizetype length) {
        const QString sql = m_text.mid(start, length).trimmed();
        if (!sql.isEmpty())
            out << QVariantMap{{u"sql"_s, sql}, {u"start"_s, start}};
    };
    if (scope == u"all") {
        for (const StatementSpan &s : std::as_const(m_spans))
            add(s.start, s.length);
    } else if (scope == u"selection" && selectionEnd > selectionStart) {
        // The selection is split on its own, so a part of a statement runs as selected.
        const QString selected = m_text.mid(selectionStart, selectionEnd - selectionStart);
        const IDialect *d = dialect();
        if (d) {
            for (const StatementSpan &s : d->split(selected))
                add(selectionStart + s.start, s.length);
        }
    } else {
        const int index = statementIndexAt(m_cursor);
        if (index >= 0)
            add(m_spans.at(index).start, m_spans.at(index).length);
    }
    return out;
}

int EditorController::lineAt(int position) const
{
    if (!m_document)
        return 0;
    const QTextBlock block = m_document->findBlock(position);
    return block.isValid() ? block.blockNumber() : m_document->blockCount() - 1;
}

} // namespace owl::app
