#include "TextView.h"

#include "Hotkeys.h"
#include "Look.h"

#include <QAbstractTextDocumentLayout>
#include <QContextMenuEvent>
#include <QScrollBar>
#include <QTextCursor>
#include <QTextDocument>

namespace {

QTextCharFormat formatOf(quint8 style)
{
    QTextCharFormat f;
    if (style & (TextStyle::Separator | TextStyle::Injected))
        f.setForeground(Look::colors().injected);
    else if (style & TextStyle::Comment)
        f.setForeground(Look::colors().comment);
    else if (style & TextStyle::Erased)
        f.setForeground(Look::colors().erased);
    if (style & TextStyle::Marked)
        f.setFontUnderline(true);
    return f;
}

} // namespace

TextView::TextView(QWidget *parent) : QTextEdit(parent)
{
    setReadOnly(true);
    setAcceptRichText(false);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    setFont(QFont(QStringLiteral("Arial")));
    setFontSize(12);
    viewport()->setMouseTracking(true);
}

void TextView::setFontSize(int points)
{
    // The size the original gets at 96 dpi: 12 pt is 16 px.
    QFont f = font();
    f.setPixelSize(Look::pointsToPixels(points));
    setFont(f);
}

void TextView::keyPressEvent(QKeyEvent *e)
{
    // Memo4KeyDown.
    switch (Hotkeys::textAction(e)) {
    case Hotkeys::TextAction::Delete:
        emit deleteRequested();
        break;
    case Hotkeys::TextAction::Mark:
        emit markRequested();
        break;
    case Hotkeys::TextAction::Copy:
        if (textCursor().hasSelection())
            emit copyRequested();
        break;
    case Hotkeys::TextAction::None:
        QTextEdit::keyPressEvent(e);
        return;
    }
    e->accept();
}

void TextView::contextMenuEvent(QContextMenuEvent *e)
{
    emit menuRequested(e->globalPos());
}

void TextView::mouseMoveEvent(QMouseEvent *e)
{
    QTextEdit::mouseMoveEvent(e);
    const QPointF point = e->position() + QPointF(horizontalScrollBar()->value(), verticalScrollBar()->value());
    emit hovered(document()->documentLayout()->hitTest(point, Qt::ExactHit), e->globalPosition().toPoint());
}

void TextView::setModel(const TextModel &m)
{
    const QSignalBlocker blocker(this);
    const bool append = canAppend(m);
    if (!append)
        setPlainText(QString());
    QTextDocument *doc = document();
    qsizetype pos = append ? m_renderedText.size() : 0;
    if (pos < m.text.size() || !append) {
        // Insert each piece with its format, so the document only lays out the affected text.
        doc->setUndoRedoEnabled(false);
        QTextCursor c(doc);
        if (append)
            c.setPosition(doc->characterCount() - 1);
        else
            m_baseFormat = c.charFormat();
        c.beginEditBlock();
        for (qsizetype i = append ? m_renderedRuns.size() : 0; i < m.runs.size(); ++i) {
            const TextRun &r = m.runs[i];
            if (r.start > pos)
                c.insertText(m.text.mid(pos, r.start - pos), m_baseFormat);
            QTextCharFormat f = m_baseFormat;
            f.merge(formatOf(r.style));
            c.insertText(m.text.mid(r.start, r.length), f);
            pos = r.start + r.length;
        }
        if (pos < m.text.size())
            c.insertText(m.text.mid(pos), m_baseFormat);
        c.endEditBlock();
    }
    doc->setUndoRedoEnabled(true);
    moveCursor(QTextCursor::Start);
    if (append) {
        setExtraSelections({});
        horizontalScrollBar()->setValue(horizontalScrollBar()->minimum());
        verticalScrollBar()->setValue(verticalScrollBar()->minimum());
    }
    m_renderedDocument = doc;
    m_renderedRevision = doc->revision();
    m_renderedDark = Look::isDark();
    m_renderedText = m.text;
    m_renderedRuns = m.runs;
}

bool TextView::canAppend(const TextModel &model) const
{
    const QTextDocument *doc = document();
    const qsizetype end = m_renderedText.size();
    if (m_renderedDocument != doc || m_renderedRevision != doc->revision()
        || m_renderedDark != Look::isDark() || end != doc->characterCount() - 1
        || m_renderedRuns.size() > model.runs.size() || !model.text.startsWith(m_renderedText))
        return false;

    // Qt can combine CR and LF passed in one insertion into one paragraph break.
    if (end > 0 && end < model.text.size() && model.text[end - 1] == u'\r' && model.text[end] == u'\n')
        return false;

    const auto sameRun = [](const TextRun &a, const TextRun &b) {
        return a.start == b.start && a.length == b.length && a.style == b.style;
    };
    return std::equal(m_renderedRuns.cbegin(), m_renderedRuns.cend(), model.runs.cbegin(), sameRun)
           && (m_renderedRuns.size() == model.runs.size() || model.runs[m_renderedRuns.size()].start >= end);
}

void TextView::setVisibleRange(int from, int to)
{
    QList<QTextEdit::ExtraSelection> selections;
    if (from < to) {
        QTextEdit::ExtraSelection s;
        s.cursor = QTextCursor(document());
        s.cursor.setPosition(from);
        s.cursor.setPosition(std::min(to, document()->characterCount() - 1), QTextCursor::KeepAnchor);
        s.format.setBackground(Look::colors().visible);
        selections.append(s);
    }
    setExtraSelections(selections);
}

int TextView::selectionStart() const
{
    return textCursor().selectionStart();
}

int TextView::selectionLength() const
{
    const QTextCursor c = textCursor();
    return c.selectionEnd() - c.selectionStart();
}
