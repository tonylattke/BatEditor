#include "CodeEditor.h"

#include "Minimap.h"
#include "Theme.h"

#include <QApplication>
#include <QClipboard>
#include <QKeyEvent>
#include <QPainter>
#include <QFocusEvent>
#include <QSet>
#include <QListWidget>
#include <QRegularExpression>
#include <QWheelEvent>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextLayout>
#include <QTimer>

#include <algorithm>
#include <functional>
#include <vector>

// ---------------------------------------------------------------------------
// Margen de números de línea
// ---------------------------------------------------------------------------
class LineNumberArea : public QWidget
{
public:
    explicit LineNumberArea(CodeEditor *editor) : QWidget(editor), m_editor(editor) { setMouseTracking(true); }
    QSize sizeHint() const override { return {m_editor->lineNumberAreaWidth(), 0}; }

protected:
    void paintEvent(QPaintEvent *event) override { m_editor->lineNumberAreaPaintEvent(event); }
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton)
            m_editor->lineNumberAreaMousePress(event->position().toPoint());
    }
    void mouseMoveEvent(QMouseEvent *event) override { m_editor->lineNumberAreaMouseMove(event->position().toPoint()); }
    void leaveEvent(QEvent *) override { m_editor->lineNumberAreaMouseMove(QPoint(-1, -1)); }

private:
    CodeEditor *m_editor;
};

namespace {

constexpr int kMaxSearchMatches = 10000;
constexpr int kFoldColumnWidth = 16;

QString leadingWhitespace(const QString &line)
{
    int i = 0;
    while (i < line.size() && (line.at(i) == QLatin1Char(' ') || line.at(i) == QLatin1Char('\t')))
        ++i;
    return line.left(i);
}

QString normalizedSelection(const QTextCursor &c)
{
    QString s = c.selectedText();
    s.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    s.replace(QChar::LineSeparator, QLatin1Char('\n'));
    return s;
}

// Ctrl+Shift+[ pliega (-1) y Ctrl+Shift+] despliega (+1). Con Shift, según la
// distribución del teclado llega la tecla del corchete o la de la llave.
int isFoldKey(const QKeyEvent *e)
{
    const auto mods = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    if (mods != (Qt::ControlModifier | Qt::ShiftModifier))
        return 0;
    switch (e->key()) {
    case Qt::Key_BracketLeft:
    case Qt::Key_BraceLeft:
        return -1;
    case Qt::Key_BracketRight:
    case Qt::Key_BraceRight:
        return 1;
    default:
        return 0;
    }
}

bool cursorLess(const QTextCursor &a, const QTextCursor &b)
{
    return a.selectionStart() < b.selectionStart()
        || (a.selectionStart() == b.selectionStart() && a.selectionEnd() < b.selectionEnd());
}

} // namespace

// ---------------------------------------------------------------------------
// Construcción y configuración
// ---------------------------------------------------------------------------
CodeEditor::CodeEditor(QWidget *parent)
    : QPlainTextEdit(parent)
    , m_lineNumberArea(new LineNumberArea(this))
{
    setFont(Theme::editorFont());
    setLineWrapMode(QPlainTextEdit::NoWrap);
    setCursorWidth(2);
    setFrameShape(QFrame::NoFrame);
    setTabChangesFocus(false);
    setCenterOnScroll(false);
    setIndentWidth(4);

    const Theme::Colors &c = Theme::colors();
    QPalette p = palette();
    p.setColor(QPalette::Base, c.background);
    p.setColor(QPalette::Text, c.foreground);
    p.setColor(QPalette::Highlight, c.selection);
    p.setColor(QPalette::HighlightedText, c.foreground);
    setPalette(p);

    connect(this, &QPlainTextEdit::blockCountChanged, this, &CodeEditor::updateLineNumberAreaWidth);
    connect(this, &QPlainTextEdit::updateRequest, this, &CodeEditor::updateLineNumberArea);
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        if (!m_foldedAnchors.isEmpty())
            revealBlock(textCursor().blockNumber());
        updateExtraSelections();
        Q_EMIT cursorsChanged();
    });
    connect(this, &QPlainTextEdit::selectionChanged, this, &CodeEditor::updateExtraSelections);
    m_foldTimer = new QTimer(this);
    m_foldTimer->setSingleShot(true);
    m_foldTimer->setInterval(150);
    connect(m_foldTimer, &QTimer::timeout, this, &CodeEditor::recomputeFoldRanges);
    connect(document(), &QTextDocument::contentsChanged, this, [this] {
        if (m_searchActive)
            recomputeSearchMatches();
        m_foldTimer->start();
        viewport()->update();
    });

    m_minimap = new Minimap(this);
    m_minimap->hide();

    updateLineNumberAreaWidth();
    updateExtraSelections();
}

void CodeEditor::setIndentWidth(int spaces)
{
    m_indentWidth = qBound(1, spaces, 16);
    setTabStopDistance(fontMetrics().horizontalAdvance(QLatin1Char(' ')) * m_indentWidth);
}

void CodeEditor::setPersistentHighlights(const QList<QTextCursor> &ranges)
{
    m_persistentHighlights = ranges;
    updateExtraSelections();
}

void CodeEditor::setShowMinimap(bool show)
{
    m_showMinimap = show;
    m_minimap->setVisible(show);
    updateLineNumberAreaWidth();
}

void CodeEditor::updateMinimapGeometry()
{
    if (!m_showMinimap)
        return;
    const QRect vg = viewport()->geometry();
    m_minimap->setGeometry(vg.right() + 1, vg.top(), Minimap::kWidth, vg.height());
}

void CodeEditor::setShowLineNumbers(bool show)
{
    m_showLineNumbers = show;
    m_lineNumberArea->setVisible(show);
    updateLineNumberAreaWidth();
}

// ---------------------------------------------------------------------------
// Números de línea
// ---------------------------------------------------------------------------
int CodeEditor::lineNumberAreaWidth() const
{
    if (!m_showLineNumbers)
        return 0;
    int digits = 1;
    int max = qMax(1, blockCount());
    while (max >= 10) {
        max /= 10;
        ++digits;
    }
    digits = qMax(digits, 3);
    return 12 + fontMetrics().horizontalAdvance(QLatin1Char('9')) * digits + kFoldColumnWidth;
}

void CodeEditor::updateLineNumberAreaWidth()
{
    setViewportMargins(lineNumberAreaWidth(), 0, m_showMinimap ? Minimap::kWidth : 0, 0);
    updateMinimapGeometry();
}

void CodeEditor::updateLineNumberArea(const QRect &rect, int dy)
{
    if (dy)
        m_lineNumberArea->scroll(0, dy);
    else
        m_lineNumberArea->update(0, rect.y(), m_lineNumberArea->width(), rect.height());
    if (rect.contains(viewport()->rect()))
        updateLineNumberAreaWidth();
}

void CodeEditor::resizeEvent(QResizeEvent *e)
{
    QPlainTextEdit::resizeEvent(e);
    const QRect cr = contentsRect();
    m_lineNumberArea->setGeometry(QRect(cr.left(), cr.top(), lineNumberAreaWidth(), cr.height()));
    updateMinimapGeometry();
}

void CodeEditor::changeEvent(QEvent *e)
{
    QPlainTextEdit::changeEvent(e);
    if (e->type() == QEvent::FontChange) {
        setTabStopDistance(fontMetrics().horizontalAdvance(QLatin1Char(' ')) * m_indentWidth);
        updateLineNumberAreaWidth();
        m_lineNumberArea->update();
    }
}

void CodeEditor::lineNumberAreaPaintEvent(QPaintEvent *event)
{
    const Theme::Colors &colors = Theme::colors();
    QPainter painter(m_lineNumberArea);
    painter.fillRect(event->rect(), colors.background);
    painter.setFont(font());

    // Líneas que contienen algún cursor
    QSet<int> activeLines;
    for (const QTextCursor &c : allCursors())
        activeLines.insert(c.blockNumber());

    QTextBlock block = firstVisibleBlock();
    int blockNumber = block.blockNumber();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    int bottom = top + qRound(blockBoundingRect(block).height());
    const int width = m_lineNumberArea->width() - kFoldColumnWidth - 2;
    const int lineHeight = fontMetrics().height();
    const qreal arrow = qBound(3.0, lineHeight * 0.22, 6.0);
    painter.setRenderHint(QPainter::Antialiasing);

    while (block.isValid() && top <= event->rect().bottom()) {
        if (block.isVisible() && bottom >= event->rect().top()) {
            const bool active = activeLines.contains(blockNumber);
            painter.setPen(active ? colors.lineNumberActive : colors.lineNumber);
            painter.drawText(0, top, width, lineHeight, Qt::AlignRight, QString::number(blockNumber + 1));

            if (m_foldRanges.contains(blockNumber)) {
                const bool folded = isFolded(blockNumber);
                const QPointF c(m_lineNumberArea->width() - kFoldColumnWidth / 2.0, top + lineHeight / 2.0);
                QPolygonF tri;
                if (folded)
                    tri << QPointF(c.x() - arrow * 0.6, c.y() - arrow) << QPointF(c.x() + arrow * 0.8, c.y())
                        << QPointF(c.x() - arrow * 0.6, c.y() + arrow);
                else
                    tri << QPointF(c.x() - arrow, c.y() - arrow * 0.6) << QPointF(c.x() + arrow, c.y() - arrow * 0.6)
                        << QPointF(c.x(), c.y() + arrow * 0.8);
                const bool hot = folded || blockNumber == m_foldHoverBlock;
                painter.setPen(Qt::NoPen);
                painter.setBrush(hot ? colors.lineNumberActive : colors.lineNumber);
                painter.drawPolygon(tri);
            }
        }
        block = block.next();
        top = bottom;
        bottom = top + qRound(blockBoundingRect(block).height());
        ++blockNumber;
    }
}

// ---------------------------------------------------------------------------
// Pintado de cursores adicionales y selecciones
// ---------------------------------------------------------------------------
// Ctrl + rueda: cambia el tamaño de la fuente en vez del zoom propio de
// QPlainTextEdit, para que afecte a todas las pestañas y se guarde
void CodeEditor::wheelEvent(QWheelEvent *e)
{
    if (!(e->modifiers() & Qt::ControlModifier)) {
        m_zoomWheelDelta = 0;
        QPlainTextEdit::wheelEvent(e);
        return;
    }
    // Algunos ratones/Windows envían el giro en x cuando se pulsa una tecla modificadora
    const QPoint angle = e->angleDelta();
    m_zoomWheelDelta += angle.y() != 0 ? angle.y() : angle.x();
    while (qAbs(m_zoomWheelDelta) >= QWheelEvent::DefaultDeltasPerStep) {
        const int step = m_zoomWheelDelta > 0 ? 1 : -1;
        m_zoomWheelDelta -= step * QWheelEvent::DefaultDeltasPerStep;
        Q_EMIT fontSizeStepRequested(step);
    }
    e->accept();
}

void CodeEditor::paintEvent(QPaintEvent *e)
{
    QPlainTextEdit::paintEvent(e);
    QPainter painter(viewport());

    m_foldMarkerRects.clear();
    if (!m_foldedAnchors.isEmpty()) {
        const Theme::Colors &colors = Theme::colors();
        const QFontMetrics fm = fontMetrics();
        const QString dots = QStringLiteral("⋯");
        const int markerWidth = fm.horizontalAdvance(dots) + 10;
        const QPointF offset = contentOffset();
        for (QTextBlock block = firstVisibleBlock(); block.isValid(); block = block.next()) {
            if (!block.isVisible())
                continue;
            const QRectF geom = blockBoundingGeometry(block).translated(offset);
            if (geom.top() > e->rect().bottom())
                break;
            if (!isFolded(block.blockNumber()))
                continue;
            const QTextLayout *layout = block.layout();
            if (!layout || layout->lineCount() == 0)
                continue;
            const QTextLine line = layout->lineAt(layout->lineCount() - 1);
            const int x = int(geom.left() + line.x() + line.naturalTextWidth()) + 6;
            const int y = int(geom.top() + line.y());
            const QRect r(x, y + 2, markerWidth, int(line.height()) - 4);
            m_foldMarkerRects.insert(block.blockNumber(), r);
            painter.setPen(colors.border.lighter(130));
            painter.setBrush(colors.currentLine);
            painter.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
            painter.setPen(colors.lineNumberActive);
            painter.drawText(r, Qt::AlignCenter, dots);
        }
    }

    if (m_extraCursors.isEmpty())
        return;
    const QColor caret = Theme::colors().caret;
    for (const QTextCursor &c : std::as_const(m_extraCursors)) {
        const QRect r = cursorRect(c);
        painter.fillRect(QRect(r.x(), r.y(), 2, r.height()), caret);
    }
}

void CodeEditor::updateExtraSelections()
{
    const Theme::Colors &colors = Theme::colors();
    QList<QTextEdit::ExtraSelection> selections;

    // Línea actual (solo con un cursor y sin selección, como en la mayoría de editores)
    if (m_extraCursors.isEmpty() && !textCursor().hasSelection()) {
        QTextEdit::ExtraSelection line;
        line.format.setBackground(colors.currentLine);
        line.format.setProperty(QTextFormat::FullWidthSelection, true);
        line.cursor = textCursor();
        line.cursor.clearSelection();
        selections << line;
    }

    // Resaltados fijos (coincidencias en la pestaña de resultados)
    if (!m_persistentHighlights.isEmpty()) {
        QTextCharFormat fmt;
        fmt.setBackground(colors.findMatch);
        fmt.setForeground(colors.foreground);
        for (const QTextCursor &c : std::as_const(m_persistentHighlights)) {
            QTextEdit::ExtraSelection s;
            s.format = fmt;
            s.cursor = c;
            selections << s;
        }
    }

    // Coincidencias de búsqueda
    if (m_searchActive) {
        QTextCharFormat fmt;
        fmt.setBackground(colors.findMatch);
        for (const QTextCursor &c : std::as_const(m_searchMatches)) {
            QTextEdit::ExtraSelection s;
            s.format = fmt;
            s.cursor = c;
            selections << s;
        }
    }

    // Ocurrencias de la palabra seleccionada
    const QTextCursor main = textCursor();
    if (!m_searchActive && main.hasSelection() && m_extraCursors.isEmpty()) {
        const QString sel = main.selectedText();
        static const QRegularExpression wordRe(QStringLiteral("^\\w+$"));
        if (sel.size() <= 100 && wordRe.match(sel).hasMatch() && blockCount() < 50000) {
            QTextCharFormat fmt;
            fmt.setBackground(colors.currentLine.lighter(150));
            QTextCursor it(document());
            int guard = 0;
            const auto flags = QTextDocument::FindCaseSensitively | QTextDocument::FindWholeWords;
            while (guard++ < 2000) {
                it = document()->find(sel, it, flags);
                if (it.isNull())
                    break;
                if (it.selectionStart() == main.selectionStart())
                    continue;
                QTextEdit::ExtraSelection s;
                s.format = fmt;
                s.cursor = it;
                selections << s;
            }
        }
    }

    // Selecciones de los cursores adicionales
    QTextCharFormat selFmt;
    selFmt.setBackground(colors.selection);
    for (const QTextCursor &c : std::as_const(m_extraCursors)) {
        if (!c.hasSelection())
            continue;
        QTextEdit::ExtraSelection s;
        s.format = selFmt;
        s.cursor = c;
        selections << s;
    }

    setExtraSelections(selections);
    m_lineNumberArea->update();
    viewport()->update();
}

// ---------------------------------------------------------------------------
// Gestión de cursores múltiples
// ---------------------------------------------------------------------------
QList<QTextCursor> CodeEditor::allCursors() const
{
    QList<QTextCursor> list = m_extraCursors;
    list << textCursor();
    std::sort(list.begin(), list.end(), cursorLess);
    return list;
}

void CodeEditor::clearExtraCursors()
{
    if (m_extraCursors.isEmpty())
        return;
    m_extraCursors.clear();
    updateExtraSelections();
    Q_EMIT cursorsChanged();
}

void CodeEditor::setCursors(const QTextCursor &main, const QList<QTextCursor> &extras)
{
    m_extraCursors = extras;
    setTextCursor(main);
    normalizeCursors();
    updateExtraSelections();
    Q_EMIT cursorsChanged();
}

void CodeEditor::normalizeCursors()
{
    if (m_extraCursors.isEmpty())
        return;

    struct Entry {
        QTextCursor cursor;
        bool isMain;
    };
    QList<Entry> entries;
    for (const QTextCursor &c : std::as_const(m_extraCursors))
        entries.push_back({c, false});
    entries.push_back({textCursor(), true});
    std::sort(entries.begin(), entries.end(),
              [](const Entry &a, const Entry &b) { return cursorLess(a.cursor, b.cursor); });

    QList<Entry> merged;
    for (const Entry &e : entries) {
        if (!merged.isEmpty()) {
            Entry &last = merged.last();
            const bool samePos = !last.cursor.hasSelection() && !e.cursor.hasSelection()
                && last.cursor.position() == e.cursor.position();
            const bool overlap = e.cursor.selectionStart() < last.cursor.selectionEnd();
            if (samePos || overlap) {
                const int start = qMin(last.cursor.selectionStart(), e.cursor.selectionStart());
                const int end = qMax(last.cursor.selectionEnd(), e.cursor.selectionEnd());
                QTextCursor c(document());
                c.setPosition(start);
                c.setPosition(end, QTextCursor::KeepAnchor);
                last.cursor = c;
                last.isMain = last.isMain || e.isMain;
                continue;
            }
        }
        merged.push_back(e);
    }

    QList<QTextCursor> extras;
    QTextCursor main = textCursor();
    for (const Entry &e : std::as_const(merged)) {
        if (e.isMain)
            main = e.cursor;
        else
            extras << e.cursor;
    }
    m_extraCursors = extras;
    if (main != textCursor()) {
        const QSignalBlocker blocker(this);
        setTextCursor(main);
    }
}

void CodeEditor::applyToAllCursors(const CursorOp &op)
{
    QTextCursor main = textCursor();
    QList<QTextCursor> extras = m_extraCursors;

    QTextCursor group(document());
    group.beginEditBlock();
    op(main);
    for (QTextCursor &c : extras)
        op(c);
    group.endEditBlock();

    setCursors(main, extras);
    ensureCursorVisible();
}

QList<int> CodeEditor::selectedBlockNumbers() const
{
    QList<int> blocks;
    for (const QTextCursor &c : allCursors()) {
        const int first = document()->findBlock(c.selectionStart()).blockNumber();
        QTextBlock lastBlock = document()->findBlock(c.selectionEnd());
        int last = lastBlock.blockNumber();
        // Una selección que termina al inicio de una línea no incluye esa línea
        if (c.hasSelection() && last > first && c.selectionEnd() == lastBlock.position())
            --last;
        for (int b = first; b <= last; ++b)
            blocks << b;
    }
    std::sort(blocks.begin(), blocks.end());
    blocks.erase(std::unique(blocks.begin(), blocks.end()), blocks.end());
    return blocks;
}

void CodeEditor::addNextOccurrence()
{
    QTextCursor main = textCursor();
    if (!main.hasSelection()) {
        main.select(QTextCursor::WordUnderCursor);
        if (main.hasSelection()) {
            setTextCursor(main);
            updateExtraSelections();
        }
        return;
    }
    const QString text = main.selectedText();
    const auto flags = QTextDocument::FindCaseSensitively;

    int from = main.selectionEnd();
    for (int attempt = 0; attempt < 2; ++attempt) {
        QTextCursor found = document()->find(text, from, flags);
        if (found.isNull()) {
            from = 0; // volver al principio
            continue;
        }
        // ¿Ya existe un cursor sobre esa coincidencia?
        bool exists = false;
        for (const QTextCursor &c : allCursors())
            if (c.selectionStart() == found.selectionStart() && c.selectionEnd() == found.selectionEnd())
                exists = true;
        if (exists) {
            if (attempt == 0 && from != 0) {
                from = 0;
                continue;
            }
            return;
        }
        QList<QTextCursor> extras = m_extraCursors;
        extras << main;
        setCursors(found, extras);
        ensureCursorVisible();
        return;
    }
}

void CodeEditor::selectAllOccurrencesOfSelection()
{
    QTextCursor main = textCursor();
    if (!main.hasSelection())
        main.select(QTextCursor::WordUnderCursor);
    const QString text = main.selectedText();
    if (text.isEmpty())
        return;
    QList<QTextCursor> found;
    QTextCursor it(document());
    while (found.size() < kMaxSearchMatches) {
        it = document()->find(text, it, QTextDocument::FindCaseSensitively);
        if (it.isNull())
            break;
        found << it;
    }
    if (found.isEmpty())
        return;
    const QTextCursor last = found.takeLast();
    setCursors(last, found);
}

void CodeEditor::splitSelectionIntoLines()
{
    QList<QTextCursor> result;
    for (const QTextCursor &c : allCursors()) {
        if (!c.hasSelection()) {
            result << c;
            continue;
        }
        const int start = c.selectionStart();
        const int end = c.selectionEnd();
        QTextBlock block = document()->findBlock(start);
        while (block.isValid() && block.position() <= end) {
            const int lineStart = qMax(block.position(), start);
            const int lineEnd = qMin(block.position() + block.length() - 1, end);
            if (lineStart == end && block.position() == end && !result.isEmpty())
                break; // la selección acaba justo al inicio de esta línea
            QTextCursor lc(document());
            lc.setPosition(lineStart);
            lc.setPosition(lineEnd, QTextCursor::KeepAnchor);
            result << lc;
            block = block.next();
        }
    }
    if (result.isEmpty())
        return;
    const QTextCursor main = result.takeLast();
    setCursors(main, result);
}

void CodeEditor::addCursorAbove()
{
    const QList<QTextCursor> cursors = allCursors();
    QTextCursor ref = cursors.first();
    const int column = ref.position() - ref.block().position();
    const QTextBlock prev = ref.block().previous();
    if (!prev.isValid())
        return;
    QTextCursor c(document());
    c.setPosition(prev.position() + qMin(column, prev.length() - 1));
    QList<QTextCursor> extras = m_extraCursors;
    extras << textCursor();
    setCursors(c, extras);
    ensureCursorVisible();
}

void CodeEditor::addCursorBelow()
{
    const QList<QTextCursor> cursors = allCursors();
    QTextCursor ref = cursors.last();
    const int column = ref.position() - ref.block().position();
    const QTextBlock next = ref.block().next();
    if (!next.isValid())
        return;
    QTextCursor c(document());
    c.setPosition(next.position() + qMin(column, next.length() - 1));
    QList<QTextCursor> extras = m_extraCursors;
    extras << textCursor();
    setCursors(c, extras);
    ensureCursorVisible();
}

// ---------------------------------------------------------------------------
// Portapapeles
// ---------------------------------------------------------------------------
void CodeEditor::copyAll()
{
    const QList<QTextCursor> cursors = allCursors();
    if (cursors.size() == 1 && !cursors.first().hasSelection()) {
        // Sin selección: copia la línea completa
        QString line = cursors.first().block().text() + QLatin1Char('\n');
        QApplication::clipboard()->setText(line);
        return;
    }
    QStringList parts;
    for (const QTextCursor &c : cursors)
        parts << normalizedSelection(c);
    QApplication::clipboard()->setText(parts.join(QLatin1Char('\n')));
}

void CodeEditor::cutAll()
{
    if (isReadOnly()) {
        copyAll();
        return;
    }
    const QList<QTextCursor> cursors = allCursors();
    if (cursors.size() == 1 && !cursors.first().hasSelection()) {
        copyAll();
        QTextCursor c = textCursor();
        c.beginEditBlock();
        c.select(QTextCursor::BlockUnderCursor);
        if (c.block().blockNumber() == 0) {
            // primera línea: borra la línea y su salto
            c.movePosition(QTextCursor::StartOfBlock);
            c.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor);
            if (c.position() == c.anchor())
                c.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        }
        c.removeSelectedText();
        c.endEditBlock();
        setTextCursor(c);
        return;
    }
    copyAll();
    applyToAllCursors([](QTextCursor &c) { c.removeSelectedText(); });
}

void CodeEditor::pasteAll()
{
    if (isReadOnly())
        return;
    QString text = QApplication::clipboard()->text();
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    if (text.isEmpty())
        return;

    if (m_extraCursors.isEmpty()) {
        QTextCursor c = textCursor();
        c.insertText(text);
        setTextCursor(c);
        ensureCursorVisible();
        return;
    }

    const QStringList lines = text.split(QLatin1Char('\n'));
    const QList<QTextCursor> ordered = allCursors();
    if (lines.size() == ordered.size()) {
        // Una línea por cursor, en orden de posición
        const QTextCursor main = textCursor();
        int mainIndex = ordered.size() - 1;
        for (int i = 0; i < ordered.size(); ++i)
            if (ordered.at(i).position() == main.position() && ordered.at(i).anchor() == main.anchor())
                mainIndex = i;

        QList<QTextCursor> cursors = ordered;
        QTextCursor group(document());
        group.beginEditBlock();
        for (int i = 0; i < cursors.size(); ++i)
            cursors[i].insertText(lines.at(i));
        group.endEditBlock();

        QList<QTextCursor> extras;
        for (int i = 0; i < cursors.size(); ++i)
            if (i != mainIndex)
                extras << cursors.at(i);
        setCursors(cursors.at(mainIndex), extras);
        ensureCursorVisible();
        return;
    }
    applyToAllCursors([&text](QTextCursor &c) { c.insertText(text); });
}

// ---------------------------------------------------------------------------
// Operaciones de edición
// ---------------------------------------------------------------------------
void CodeEditor::insertNewline(QTextCursor &c) const
{
    if (c.hasSelection())
        c.removeSelectedText();
    const QString line = c.block().text();
    const int col = c.positionInBlock();
    const QString indent = leadingWhitespace(line.left(col));
    const QChar before = col > 0 ? line.at(col - 1) : QChar();
    const QChar after = col < line.size() ? line.at(col) : QChar();

    const bool opens = before == QLatin1Char('{') || before == QLatin1Char('[') || before == QLatin1Char('(');
    const bool closes = (before == QLatin1Char('{') && after == QLatin1Char('}'))
        || (before == QLatin1Char('[') && after == QLatin1Char(']'))
        || (before == QLatin1Char('(') && after == QLatin1Char(')'));

    if (closes) {
        c.insertText(QLatin1Char('\n') + indent + indentUnit());
        const int pos = c.position();
        c.insertText(QLatin1Char('\n') + indent);
        c.setPosition(pos);
    } else {
        c.insertText(QLatin1Char('\n') + indent + (opens ? indentUnit() : QString()));
    }
}

void CodeEditor::smartBackspace(QTextCursor &c, bool word) const
{
    if (c.hasSelection()) {
        c.removeSelectedText();
        return;
    }
    if (word) {
        c.movePosition(QTextCursor::PreviousWord, QTextCursor::KeepAnchor);
        c.removeSelectedText();
        return;
    }
    const QString before = c.block().text().left(c.positionInBlock());
    if (m_autoClose && !before.isEmpty()) {
        const QString line = c.block().text();
        const int col = c.positionInBlock();
        const QChar closer = closerFor(before.back());
        if (!closer.isNull() && col < line.size() && line.at(col) == closer) {
            c.movePosition(QTextCursor::Left);
            c.movePosition(QTextCursor::Right, QTextCursor::KeepAnchor, 2);
            c.removeSelectedText();
            return;
        }
    }
    if (!before.isEmpty() && before.trimmed().isEmpty() && !before.contains(QLatin1Char('\t'))) {
        // Dentro de la sangría: retrocede hasta la tabulación anterior
        const int remove = ((before.size() - 1) % m_indentWidth) + 1;
        c.movePosition(QTextCursor::Left, QTextCursor::KeepAnchor, remove);
        c.removeSelectedText();
        return;
    }
    c.deletePreviousChar();
}

void CodeEditor::toggleLineComment()
{
    if (isReadOnly() || m_lineComment.isEmpty())
        return;
    const QList<int> blocks = selectedBlockNumbers();
    if (blocks.isEmpty())
        return;

    // ¿Todas las líneas no vacías están comentadas?
    bool allCommented = true;
    int minIndent = INT_MAX;
    for (int b : blocks) {
        const QString text = document()->findBlockByNumber(b).text();
        if (text.trimmed().isEmpty())
            continue;
        const QString ws = leadingWhitespace(text);
        minIndent = qMin(minIndent, int(ws.size()));
        if (!text.mid(ws.size()).startsWith(m_lineComment))
            allCommented = false;
    }
    if (minIndent == INT_MAX)
        return;

    QTextCursor group(document());
    group.beginEditBlock();
    for (int b : blocks) {
        const QTextBlock block = document()->findBlockByNumber(b);
        const QString text = block.text();
        if (text.trimmed().isEmpty())
            continue;
        QTextCursor c(block);
        if (allCommented) {
            const int ws = leadingWhitespace(text).size();
            int len = m_lineComment.size();
            if (text.mid(ws + len, 1) == QLatin1String(" "))
                ++len;
            c.setPosition(block.position() + ws);
            c.setPosition(block.position() + ws + len, QTextCursor::KeepAnchor);
            c.removeSelectedText();
        } else {
            c.setPosition(block.position() + minIndent);
            c.insertText(m_lineComment + QLatin1Char(' '));
        }
    }
    group.endEditBlock();
    updateExtraSelections();
}

void CodeEditor::duplicateLines()
{
    if (isReadOnly())
        return;
    const QList<int> blocks = selectedBlockNumbers();
    QTextCursor group(document());
    group.beginEditBlock();
    // De abajo hacia arriba para no desplazar los números de bloque pendientes
    for (int i = blocks.size() - 1; i >= 0; --i) {
        const QTextBlock block = document()->findBlockByNumber(blocks.at(i));
        QTextCursor c(block);
        c.movePosition(QTextCursor::EndOfBlock);
        c.insertText(QLatin1Char('\n') + block.text());
    }
    group.endEditBlock();
}

// Mueve la línea del cursor (o las líneas que toca la selección) una posición
// arriba o abajo, como en Sublime: la línea vecina pasa al otro lado y la
// selección se conserva. Es un único paso de deshacer.
void CodeEditor::moveLines(bool up)
{
    if (isReadOnly())
        return;
    clearExtraCursors();
    QTextCursor cur = textCursor();
    const int anchor = cur.anchor();
    const int position = cur.position();
    QTextDocument *doc = document();
    const int start = qMin(anchor, position);
    const int end = qMax(anchor, position);
    QTextBlock first = doc->findBlock(start);
    QTextBlock last = doc->findBlock(end);
    // Una selección que acaba al principio de una línea no incluye esa línea
    if (end > start && end == last.position() && last.blockNumber() > first.blockNumber())
        last = last.previous();

    const QTextBlock neighbor = up ? first.previous() : last.next();
    if (!neighbor.isValid())
        return;
    const QString text = neighbor.text();
    const int shift = int(text.size()) + 1;

    QTextCursor c(doc);
    c.beginEditBlock();
    if (up) {
        // Copiar la vecina debajo del bloque y después quitarla de arriba
        c.setPosition(last.position() + last.length() - 1);
        c.insertText(QLatin1Char('\n') + text);
        c.setPosition(neighbor.position());
        c.setPosition(first.position(), QTextCursor::KeepAnchor);
        c.removeSelectedText();
    } else {
        // Quitar la vecina de abajo y después ponerla encima del bloque
        c.setPosition(last.position() + last.length() - 1);
        c.setPosition(neighbor.position() + neighbor.length() - 1, QTextCursor::KeepAnchor);
        c.removeSelectedText();
        c.setPosition(first.position());
        c.insertText(text + QLatin1Char('\n'));
    }
    c.endEditBlock();

    const int delta = up ? -shift : shift;
    cur.setPosition(anchor + delta);
    cur.setPosition(position + delta, QTextCursor::KeepAnchor);
    setTextCursor(cur);
    ensureCursorVisible();
}

void CodeEditor::indentSelection(bool unindent)
{
    if (isReadOnly())
        return;
    const QList<int> blocks = selectedBlockNumbers();
    QTextCursor group(document());
    group.beginEditBlock();
    for (int b : blocks) {
        const QTextBlock block = document()->findBlockByNumber(b);
        QTextCursor c(block);
        if (unindent) {
            const QString text = block.text();
            int remove = 0;
            if (text.startsWith(QLatin1Char('\t')))
                remove = 1;
            else
                while (remove < m_indentWidth && remove < text.size() && text.at(remove) == QLatin1Char(' '))
                    ++remove;
            if (remove > 0) {
                c.setPosition(block.position() + remove, QTextCursor::KeepAnchor);
                c.removeSelectedText();
            }
        } else if (!block.text().isEmpty() || blocks.size() == 1) {
            c.insertText(indentUnit());
        }
    }
    group.endEditBlock();
    updateExtraSelections();
}

void CodeEditor::goToLine(int line)
{
    const QTextBlock block = document()->findBlockByNumber(qBound(0, line - 1, blockCount() - 1));
    QTextCursor c(block);
    m_extraCursors.clear();
    setTextCursor(c);
    centerCursor();
    setFocus();
}

// ---------------------------------------------------------------------------
// Plegado
// ---------------------------------------------------------------------------
void CodeEditor::setFoldSyntax(const FoldSyntax &syntax)
{
    m_foldSyntax = syntax;
    recomputeFoldRanges();
}

bool CodeEditor::isFoldable(int blockNumber) const
{
    return m_foldRanges.contains(blockNumber);
}

bool CodeEditor::isFolded(int blockNumber) const
{
    for (const QTextCursor &anchor : m_foldedAnchors) {
        if (anchor.blockNumber() == blockNumber)
            return true;
    }
    return false;
}

void CodeEditor::fold(int blockNumber)
{
    if (m_foldTimer->isActive())
        recomputeFoldRanges();
    const auto it = m_foldRanges.constFind(blockNumber);
    if (it == m_foldRanges.cend() || isFolded(blockNumber))
        return;
    const int close = it.value();
    const QTextBlock header = document()->findBlockByNumber(blockNumber);

    // Los cursores que quedarían ocultos pasan al final de la línea de cabecera
    auto inside = [&](const QTextCursor &c) { return c.blockNumber() > blockNumber && c.blockNumber() < close; };
    m_extraCursors.erase(std::remove_if(m_extraCursors.begin(), m_extraCursors.end(), inside), m_extraCursors.end());
    if (inside(textCursor())) {
        QTextCursor c(header);
        c.movePosition(QTextCursor::EndOfBlock);
        setTextCursor(c);
    }

    m_foldedAnchors << QTextCursor(header);
    applyFolds();
}

void CodeEditor::unfold(int blockNumber)
{
    const int before = m_foldedAnchors.size();
    m_foldedAnchors.erase(std::remove_if(m_foldedAnchors.begin(), m_foldedAnchors.end(),
                                         [blockNumber](const QTextCursor &a) { return a.blockNumber() == blockNumber; }),
                          m_foldedAnchors.end());
    if (m_foldedAnchors.size() != before)
        applyFolds();
}

void CodeEditor::toggleFold(int blockNumber)
{
    if (isFolded(blockNumber))
        unfold(blockNumber);
    else
        fold(blockNumber);
}

int CodeEditor::innermostFoldAt(int blockNumber) const
{
    int best = -1;
    for (auto it = m_foldRanges.cbegin(); it != m_foldRanges.cend(); ++it) {
        if (it.key() <= blockNumber && blockNumber <= it.value() && it.key() > best && !isFolded(it.key()))
            best = it.key();
    }
    return best;
}

void CodeEditor::foldAtCursor()
{
    if (m_foldTimer->isActive())
        recomputeFoldRanges();
    const int open = innermostFoldAt(textCursor().blockNumber());
    if (open >= 0)
        fold(open);
}

void CodeEditor::unfoldAtCursor()
{
    const int line = textCursor().blockNumber();
    if (isFolded(line)) {
        unfold(line);
        return;
    }
    int best = -1;
    for (const QTextCursor &anchor : std::as_const(m_foldedAnchors)) {
        const int open = anchor.blockNumber();
        const auto it = m_foldRanges.constFind(open);
        if (it != m_foldRanges.cend() && open <= line && line <= it.value() && open > best)
            best = open;
    }
    if (best >= 0)
        unfold(best);
}

void CodeEditor::revealBlock(int blockNumber)
{
    const int before = m_foldedAnchors.size();
    m_foldedAnchors.erase(std::remove_if(m_foldedAnchors.begin(), m_foldedAnchors.end(),
                                         [&](const QTextCursor &a) {
                                             const int open = a.blockNumber();
                                             const auto it = m_foldRanges.constFind(open);
                                             return it != m_foldRanges.cend() && open < blockNumber
                                                 && blockNumber < it.value();
                                         }),
                          m_foldedAnchors.end());
    if (m_foldedAnchors.size() != before)
        applyFolds();
}

void CodeEditor::recomputeFoldRanges()
{
    m_foldTimer->stop();
    QHash<int, int> ranges = CodeFolding::computeFoldRanges(document(), m_foldSyntax);
    for (auto it = ranges.begin(); it != ranges.end();) {
        if (it.value() <= it.key() + 1)   // sin líneas interiores que ocultar
            it = ranges.erase(it);
        else
            ++it;
    }
    m_foldRanges = std::move(ranges);
    applyFolds();
    m_lineNumberArea->update();
}

void CodeEditor::applyFolds()
{
    // Se descartan las anclas repetidas y las que ya no abren un rango (p. ej. se borró la llave)
    QList<int> folded;
    QList<QTextCursor> kept;
    for (const QTextCursor &anchor : std::as_const(m_foldedAnchors)) {
        const int open = anchor.blockNumber();
        if (m_foldRanges.contains(open) && !folded.contains(open)) {
            folded << open;
            kept << anchor;
        }
    }
    m_foldedAnchors = kept;
    std::sort(folded.begin(), folded.end());

    std::vector<char> hidden(size_t(blockCount()), 0);
    int hiddenUntil = -1;
    for (int open : std::as_const(folded)) {
        const int last = m_foldRanges.value(open) - 1;
        for (int i = qMax(open + 1, hiddenUntil + 1); i <= last && i < int(hidden.size()); ++i)
            hidden[size_t(i)] = 1;
        hiddenUntil = qMax(hiddenUntil, last);
    }

    int dirtyFrom = -1;
    int dirtyTo = -1;
    int number = 0;
    for (QTextBlock block = document()->firstBlock(); block.isValid(); block = block.next(), ++number) {
        const bool visible = !hidden[size_t(number)];
        if (block.isVisible() == visible)
            continue;
        block.setVisible(visible);
        if (dirtyFrom < 0)
            dirtyFrom = block.position();
        dirtyTo = block.position() + block.length();
    }
    if (dirtyFrom >= 0) {
        document()->markContentsDirty(dirtyFrom, dirtyTo - dirtyFrom);
        ensureCursorVisible();
    }
    viewport()->update();
    m_lineNumberArea->update();
    if (m_minimap)
        m_minimap->update();
}

int CodeEditor::blockAtGutterY(int y) const
{
    QTextBlock block = firstVisibleBlock();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    while (block.isValid() && top <= y) {
        const int bottom = top + qRound(blockBoundingRect(block).height());
        if (block.isVisible() && y < bottom)
            return block.blockNumber();
        top = bottom;
        block = block.next();
    }
    return -1;
}

void CodeEditor::lineNumberAreaMousePress(const QPoint &pos)
{
    if (pos.x() < m_lineNumberArea->width() - kFoldColumnWidth - 4)
        return;
    const int block = blockAtGutterY(pos.y());
    if (block >= 0 && m_foldRanges.contains(block))
        toggleFold(block);
}

void CodeEditor::lineNumberAreaMouseMove(const QPoint &pos)
{
    const int block = pos.y() >= 0 ? blockAtGutterY(pos.y()) : -1;
    const int hover = m_foldRanges.contains(block) ? block : -1;
    const bool overArrow = hover >= 0 && pos.x() >= m_lineNumberArea->width() - kFoldColumnWidth - 4;
    m_lineNumberArea->setCursor(overArrow ? Qt::PointingHandCursor : Qt::ArrowCursor);
    if (hover != m_foldHoverBlock) {
        m_foldHoverBlock = hover;
        m_lineNumberArea->update();
    }
}

// ---------------------------------------------------------------------------
// Teclado y ratón
// ---------------------------------------------------------------------------
bool CodeEditor::isEditorCommand(QKeyEvent *e) const
{
    const auto mods = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier);
    const int key = e->key();
    if (mods == Qt::ControlModifier && (key == Qt::Key_D || key == Qt::Key_Slash))
        return true;
    if (mods == (Qt::ControlModifier | Qt::ShiftModifier) && (key == Qt::Key_L || key == Qt::Key_D))
        return true;
    if (mods == (Qt::ControlModifier | Qt::ShiftModifier) && (key == Qt::Key_Up || key == Qt::Key_Down))
        return true;
    if (mods == (Qt::ControlModifier | Qt::AltModifier) && (key == Qt::Key_Up || key == Qt::Key_Down))
        return true;
    if (mods == Qt::AltModifier && key == Qt::Key_F3)
        return true;
    if (isFoldKey(e) != 0)
        return true;
    if (e->matches(QKeySequence::Copy) || e->matches(QKeySequence::Cut) || e->matches(QKeySequence::Paste))
        return true;
    if (key == Qt::Key_Escape && !m_extraCursors.isEmpty())
        return true;
    return false;
}

bool CodeEditor::handleEditorCommand(QKeyEvent *e)
{
    const auto mods = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier);
    const int key = e->key();

    if (e->matches(QKeySequence::Copy)) { copyAll(); return true; }
    if (e->matches(QKeySequence::Cut)) { cutAll(); return true; }
    if (e->matches(QKeySequence::Paste)) { pasteAll(); return true; }

    if (mods == Qt::ControlModifier && key == Qt::Key_D) { addNextOccurrence(); return true; }
    if (mods == Qt::ControlModifier && key == Qt::Key_Slash) { toggleLineComment(); return true; }
    if (mods == (Qt::ControlModifier | Qt::ShiftModifier) && key == Qt::Key_L) { splitSelectionIntoLines(); return true; }
    if (mods == (Qt::ControlModifier | Qt::ShiftModifier) && key == Qt::Key_D) { duplicateLines(); return true; }
    if (mods == (Qt::ControlModifier | Qt::ShiftModifier) && key == Qt::Key_Up) { moveLines(true); return true; }
    if (mods == (Qt::ControlModifier | Qt::ShiftModifier) && key == Qt::Key_Down) { moveLines(false); return true; }
    if (mods == (Qt::ControlModifier | Qt::AltModifier) && key == Qt::Key_Up) { addCursorAbove(); return true; }
    if (mods == (Qt::ControlModifier | Qt::AltModifier) && key == Qt::Key_Down) { addCursorBelow(); return true; }
    if (mods == Qt::AltModifier && key == Qt::Key_F3) { selectAllOccurrencesOfSelection(); return true; }
    if (const int fold = isFoldKey(e)) {
        if (fold < 0)
            foldAtCursor();
        else
            unfoldAtCursor();
        return true;
    }
    if (key == Qt::Key_Escape && !m_extraCursors.isEmpty()) { clearExtraCursors(); return true; }
    return false;
}

bool CodeEditor::event(QEvent *e)
{
    // Reclama los atajos propios antes de que los capture una QAction del menú
    if (e->type() == QEvent::ShortcutOverride) {
        auto *ke = static_cast<QKeyEvent *>(e);
        if (isCompletionVisible()
            && (ke->key() == Qt::Key_Tab || ke->key() == Qt::Key_Backtab || ke->key() == Qt::Key_Escape
                || ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter || ke->key() == Qt::Key_Up
                || ke->key() == Qt::Key_Down)
            && !(ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
            e->accept();
            return true;
        }
        if (isEditorCommand(ke)) {
            e->accept();
            return true;
        }
    }
    return QPlainTextEdit::event(e);
}

void CodeEditor::handleKeyPress(QKeyEvent *e)
{
    if (handleEditorCommand(e))
        return;

    if (!m_extraCursors.isEmpty()) {
        if (handleMultiCursorKey(e))
            return;
        // Cualquier otra tecla (deshacer, seleccionar todo...) vuelve a un solo cursor
        m_extraCursors.clear();
        updateExtraSelections();
        Q_EMIT cursorsChanged();
    }

    if (isReadOnly()) {
        QPlainTextEdit::keyPressEvent(e);
        return;
    }

    const auto mods = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier);
    QTextCursor c = textCursor();

    switch (e->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (mods == Qt::NoModifier) {
            c.beginEditBlock();
            insertNewline(c);
            c.endEditBlock();
            setTextCursor(c);
            ensureCursorVisible();
            return;
        }
        break;
    case Qt::Key_Tab:
        if (mods == Qt::NoModifier) {
            if (c.hasSelection() && c.block() != document()->findBlock(c.selectionEnd())) {
                indentSelection(false);
            } else {
                const int col = c.positionInBlock();
                c.insertText(QString(m_indentWidth - (col % m_indentWidth), QLatin1Char(' ')));
                setTextCursor(c);
            }
            return;
        }
        break;
    case Qt::Key_Backtab:
        indentSelection(true);
        return;
    case Qt::Key_Backspace:
        if (mods == Qt::NoModifier || mods == Qt::ShiftModifier) {
            smartBackspace(c, false);
            setTextCursor(c);
            return;
        }
        break;
    default:
        break;
    }
    // Texto normal con cierre automático (Ctrl+Alt se permite: AltGr en Windows)
    const QString text = e->text();
    const bool plainCtrl = (mods & Qt::ControlModifier) && !(mods & Qt::AltModifier);
    if (m_autoClose && text.size() == 1 && text.at(0).isPrint() && !plainCtrl) {
        c.beginEditBlock();
        typeText(c, text);
        c.endEditBlock();
        setTextCursor(c);
        ensureCursorVisible();
        return;
    }
    QPlainTextEdit::keyPressEvent(e);
}

bool CodeEditor::handleMultiCursorKey(QKeyEvent *e)
{
    const auto mods = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier);
    const bool shift = mods & Qt::ShiftModifier;
    const bool ctrl = mods & Qt::ControlModifier;
    const bool alt = mods & Qt::AltModifier;
    const auto anchorMode = shift ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor;

    auto move = [&](QTextCursor::MoveOperation op, bool collapseToStart) {
        applyToAllCursors([&](QTextCursor &c) {
            if (!shift && c.hasSelection() && (op == QTextCursor::Left || op == QTextCursor::Right)) {
                c.setPosition(collapseToStart ? c.selectionStart() : c.selectionEnd());
                return;
            }
            c.movePosition(op, anchorMode);
        });
    };

    switch (e->key()) {
    case Qt::Key_Left:
        move(ctrl ? QTextCursor::PreviousWord : QTextCursor::Left, true);
        return true;
    case Qt::Key_Right:
        move(ctrl ? QTextCursor::NextWord : QTextCursor::Right, false);
        return true;
    case Qt::Key_Up:
        if (ctrl) return false;
        move(QTextCursor::Up, true);
        return true;
    case Qt::Key_Down:
        if (ctrl) return false;
        move(QTextCursor::Down, false);
        return true;
    case Qt::Key_Home:
        move(QTextCursor::StartOfLine, true);
        return true;
    case Qt::Key_End:
        move(QTextCursor::EndOfLine, false);
        return true;
    default:
        break;
    }

    if (isReadOnly())
        return false;

    switch (e->key()) {
    case Qt::Key_Backspace:
        applyToAllCursors([&](QTextCursor &c) { smartBackspace(c, ctrl); });
        return true;
    case Qt::Key_Delete:
        applyToAllCursors([&](QTextCursor &c) {
            if (c.hasSelection())
                c.removeSelectedText();
            else if (ctrl) {
                c.movePosition(QTextCursor::NextWord, QTextCursor::KeepAnchor);
                c.removeSelectedText();
            } else
                c.deleteChar();
        });
        return true;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        applyToAllCursors([this](QTextCursor &c) { insertNewline(c); });
        return true;
    case Qt::Key_Tab:
        applyToAllCursors([this](QTextCursor &c) {
            const int col = c.positionInBlock();
            c.insertText(QString(m_indentWidth - (col % m_indentWidth), QLatin1Char(' ')));
        });
        return true;
    case Qt::Key_Backtab:
        indentSelection(true);
        return true;
    default:
        break;
    }

    // Texto normal. Ctrl+Alt se permite porque AltGr en Windows se reporta así.
    const QString text = e->text();
    const bool plainCtrl = ctrl && !alt;
    if (!text.isEmpty() && !plainCtrl && text.at(0).isPrint()) {
        applyToAllCursors([this, &text](QTextCursor &c) { typeText(c, text); });
        return true;
    }
    return false;
}

void CodeEditor::mousePressEvent(QMouseEvent *e)
{
    hideCompletion();
    if (e->button() == Qt::LeftButton && !m_foldMarkerRects.isEmpty()) {
        const QPoint pos = e->position().toPoint();
        for (auto it = m_foldMarkerRects.cbegin(); it != m_foldMarkerRects.cend(); ++it) {
            if (it.value().contains(pos)) {
                unfold(it.key());
                return;
            }
        }
    }
    if (e->button() == Qt::LeftButton && (e->modifiers() & Qt::ControlModifier)
        && !(e->modifiers() & Qt::ShiftModifier)) {
        // Ctrl+clic: añade (o quita) un cursor
        const QTextCursor clicked = cursorForPosition(e->position().toPoint());
        const QTextCursor main = textCursor();
        QList<QTextCursor> extras = m_extraCursors;
        for (int i = 0; i < extras.size(); ++i) {
            if (extras.at(i).position() == clicked.position()) {
                extras.removeAt(i);
                setCursors(main, extras);
                return;
            }
        }
        if (main.position() == clicked.position() && !extras.isEmpty()) {
            const QTextCursor newMain = extras.takeLast();
            setCursors(newMain, extras);
            return;
        }
        extras << main;
        setCursors(clicked, extras);
        return;
    }
    if (e->button() == Qt::LeftButton && !m_extraCursors.isEmpty())
        clearExtraCursors();
    QPlainTextEdit::mousePressEvent(e);
}

// ---------------------------------------------------------------------------
// Búsqueda y reemplazo
// ---------------------------------------------------------------------------
void CodeEditor::setSearch(const QString &pattern, const SearchOptions &options)
{
    if (pattern.isEmpty()) {
        clearSearch();
        return;
    }
    QString expr = options.regex ? pattern : QRegularExpression::escape(pattern);
    if (options.wholeWord)
        expr = QStringLiteral("\\b(?:%1)\\b").arg(expr);
    QRegularExpression::PatternOptions opts = QRegularExpression::UseUnicodePropertiesOption;
    if (!options.caseSensitive)
        opts |= QRegularExpression::CaseInsensitiveOption;
    m_searchRegex = QRegularExpression(expr, opts);
    m_searchCaseSensitive = options.caseSensitive;
    m_searchActive = m_searchRegex.isValid();
    recomputeSearchMatches();
}

void CodeEditor::clearSearch()
{
    m_searchActive = false;
    m_searchMatches.clear();
    m_searchRegex = QRegularExpression();
    updateExtraSelections();
}

void CodeEditor::recomputeSearchMatches()
{
    m_searchMatches.clear();
    if (m_searchActive) {
        // QTextDocument::find decide mayúsculas/minúsculas con su propio indicador
        const QTextDocument::FindFlags flags = m_searchCaseSensitive
            ? QTextDocument::FindCaseSensitively : QTextDocument::FindFlags();
        QTextCursor it(document());
        while (m_searchMatches.size() < kMaxSearchMatches) {
            it = document()->find(m_searchRegex, it, flags);
            if (it.isNull())
                break;
            if (!it.hasSelection()) {
                // Coincidencia vacía (p. ej. "^"): avanza para no entrar en bucle
                if (!it.movePosition(QTextCursor::NextCharacter))
                    break;
                continue;
            }
            m_searchMatches << it;
        }
    }
    updateExtraSelections();
}

int CodeEditor::currentSearchIndex() const
{
    const QTextCursor c = textCursor();
    for (int i = 0; i < m_searchMatches.size(); ++i)
        if (m_searchMatches.at(i).selectionStart() == c.selectionStart()
            && m_searchMatches.at(i).selectionEnd() == c.selectionEnd())
            return i;
    return -1;
}

bool CodeEditor::findNext(bool backward)
{
    if (!m_searchActive || m_searchMatches.isEmpty())
        return false;
    const QTextCursor c = textCursor();
    int index = -1;
    if (!backward) {
        for (int i = 0; i < m_searchMatches.size(); ++i)
            if (m_searchMatches.at(i).selectionStart() >= c.selectionEnd()
                && !(m_searchMatches.at(i).selectionStart() == c.selectionStart() && c.hasSelection())) {
                index = i;
                break;
            }
        if (index < 0)
            index = 0;
    } else {
        for (int i = m_searchMatches.size() - 1; i >= 0; --i)
            if (m_searchMatches.at(i).selectionEnd() <= c.selectionStart()) {
                index = i;
                break;
            }
        if (index < 0)
            index = m_searchMatches.size() - 1;
    }
    m_extraCursors.clear();
    setTextCursor(m_searchMatches.at(index));
    centerCursor();
    return true;
}

bool CodeEditor::replaceCurrent(const QString &replacement)
{
    if (isReadOnly() || !m_searchActive)
        return false;
    if (currentSearchIndex() < 0)
        return findNext(false);
    QTextCursor c = textCursor();
    QString text = normalizedSelection(c);
    text.replace(m_searchRegex, replacement);
    c.insertText(text);
    setTextCursor(c);
    findNext(false);
    return true;
}

int CodeEditor::replaceAll(const QString &replacement)
{
    if (isReadOnly() || !m_searchActive || m_searchMatches.isEmpty())
        return 0;
    QList<QTextCursor> matches = m_searchMatches;
    const bool wasActive = m_searchActive;
    m_searchActive = false; // evita recalcular en cada sustitución
    QTextCursor group(document());
    group.beginEditBlock();
    for (QTextCursor &c : matches) {
        QString text = normalizedSelection(c);
        text.replace(m_searchRegex, replacement);
        c.insertText(text);
    }
    group.endEditBlock();
    m_searchActive = wasActive;
    recomputeSearchMatches();
    return matches.size();
}

bool CodeEditor::selectAllMatches()
{
    if (!m_searchActive || m_searchMatches.isEmpty())
        return false;
    QList<QTextCursor> found = m_searchMatches;
    const QTextCursor main = found.takeLast();
    setCursors(main, found);
    setFocus();
    return true;
}

// ---------------------------------------------------------------------------
// Cierre automático de paréntesis, corchetes, llaves, comillas y etiquetas
// ---------------------------------------------------------------------------
void CodeEditor::setAutoPairs(const QString &pairs, bool closeTags)
{
    m_autoPairs = pairs;
    m_autoCloseTags = closeTags;
}

QChar CodeEditor::closerFor(QChar opener) const
{
    for (int i = 0; i + 1 < m_autoPairs.size(); i += 2)
        if (m_autoPairs.at(i) == opener)
            return m_autoPairs.at(i + 1);
    return QChar();
}

bool CodeEditor::isCloser(QChar ch) const
{
    for (int i = 1; i < m_autoPairs.size(); i += 2)
        if (m_autoPairs.at(i) == ch)
            return true;
    return false;
}

namespace {
bool isWordChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_');
}

// ¿Hay un número impar de comillas `q` sin escapar antes de la columna? (estamos dentro de una cadena)
bool insideString(const QString &before, QChar q)
{
    bool inside = false;
    for (int i = 0; i < before.size(); ++i) {
        if (before.at(i) == QLatin1Char('\\')) {
            ++i;
            continue;
        }
        if (before.at(i) == q)
            inside = !inside;
    }
    return inside;
}
} // namespace

void CodeEditor::typeText(QTextCursor &c, const QString &text) const
{
    if (!m_autoClose || text.size() != 1 || m_autoPairs.isEmpty()) {
        c.insertText(text);
        if (m_autoClose && m_autoCloseTags && text == QLatin1String(">"))
            closeHtmlTag(c);
        return;
    }
    const QChar ch = text.at(0);
    const QChar closer = closerFor(ch);
    const QString line = c.block().text();
    const int col = c.positionInBlock();
    const QChar prev = col > 0 ? line.at(col - 1) : QChar();
    const QChar next = col < line.size() ? line.at(col) : QChar();
    const bool isQuote = !closer.isNull() && closer == ch;

    // 1) Con selección: envolverla ("texto" -> (texto)) y dejarla seleccionada
    if (!closer.isNull() && c.hasSelection()) {
        const int start = c.selectionStart();
        const int end = c.selectionEnd();
        const QString selected = c.selectedText();
        c.beginEditBlock();
        c.insertText(ch + selected + closer);
        c.endEditBlock();
        c.setPosition(start + 1);
        c.setPosition(end + 1, QTextCursor::KeepAnchor);
        return;
    }

    // 2) Escribir el cierre que ya está justo delante: se salta en vez de duplicarlo
    if (!c.hasSelection() && next == ch && (isCloser(ch) || isQuote)) {
        c.movePosition(QTextCursor::Right);
        return;
    }

    // 3) Apertura: se inserta la pareja si delante no hay texto pegado
    if (!closer.isNull() && !c.hasSelection()) {
        const bool nextAllows = next.isNull() || next.isSpace() || isCloser(next)
            || QStringLiteral(",;:").contains(next);
        bool pair = nextAllows;
        if (isQuote) {
            // No en palabras ("don't"), tras una barra de escape ni para cerrar una cadena abierta
            if (isWordChar(prev) || prev == QLatin1Char('\\') || insideString(line.left(col), ch))
                pair = false;
        }
        if (pair) {
            c.beginEditBlock();
            c.insertText(QString(ch) + closer);
            c.endEditBlock();
            c.movePosition(QTextCursor::Left);
            return;
        }
    }
    c.insertText(text);
    if (m_autoCloseTags && ch == QLatin1Char('>'))
        closeHtmlTag(c);
}

// HTML/XML: al escribir '>' de "<div class='x'>" añade "</div>" detrás del cursor
void CodeEditor::closeHtmlTag(QTextCursor &c) const
{
    static const QStringList voidTags = {
        QStringLiteral("area"), QStringLiteral("base"),  QStringLiteral("br"),    QStringLiteral("col"),
        QStringLiteral("embed"), QStringLiteral("hr"),   QStringLiteral("img"),   QStringLiteral("input"),
        QStringLiteral("link"), QStringLiteral("meta"),  QStringLiteral("param"), QStringLiteral("source"),
        QStringLiteral("track"), QStringLiteral("wbr")};
    const QString before = c.block().text().left(c.positionInBlock());   // termina en '>'
    if (before.endsWith(QLatin1String("/>")) || before.endsWith(QLatin1String("->")))
        return;
    static const QRegularExpression openTag(QStringLiteral("<([A-Za-z][\\w:.-]*)(?:\\s[^<>]*)?>$"));
    const QRegularExpressionMatch m = openTag.match(before);
    if (!m.hasMatch())
        return;
    const QString tag = m.captured(1);
    if (voidTags.contains(tag.toLower()))
        return;
    const QString after = c.block().text().mid(c.positionInBlock());
    if (after.startsWith(QStringLiteral("</") + tag))
        return;
    const int pos = c.position();
    c.insertText(QStringLiteral("</%1>").arg(tag));
    c.setPosition(pos);
}

// ---------------------------------------------------------------------------
// Autocompletado de palabras: lista bajo el cursor con las palabras del
// proyecto, del documento y del lenguaje que empiezan por lo escrito
// ---------------------------------------------------------------------------
namespace {
bool isCompletionChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_');
}
} // namespace

void CodeEditor::setWordCompletionEnabled(bool enabled)
{
    m_wordCompletion = enabled;
    if (!enabled)
        hideCompletion();
}

bool CodeEditor::isCompletionVisible() const
{
    return m_completion && m_completion->isVisible();
}

QStringList CodeEditor::completionItems() const
{
    QStringList out;
    if (m_completion)
        for (int i = 0; i < m_completion->count(); ++i)
            out << m_completion->item(i)->text();
    return out;
}

int CodeEditor::completionIndex() const
{
    return m_completion ? m_completion->currentRow() : -1;
}

void CodeEditor::hideCompletion()
{
    if (m_completion)
        m_completion->hide();
}

void CodeEditor::focusOutEvent(QFocusEvent *e)
{
    hideCompletion();
    QPlainTextEdit::focusOutEvent(e);
}

// Parte de palabra justo antes del cursor ("m_ed|")
QString CodeEditor::completionPrefix() const
{
    const QTextCursor c = textCursor();
    const QString before = c.block().text().left(c.positionInBlock());
    int start = before.size();
    while (start > 0 && isCompletionChar(before.at(start - 1)))
        --start;
    const QString prefix = before.mid(start);
    // Un número no es el principio de una palabra
    if (!prefix.isEmpty() && prefix.at(0).isDigit())
        return QString();
    return prefix;
}

QStringList CodeEditor::documentWords() const
{
    if (m_docWordsRevision != document()->revision()) {
        static const QRegularExpression word(QStringLiteral("[\\p{L}_][\\p{L}\\p{N}_]{2,}"));
        QSet<QString> set;
        auto it = word.globalMatch(toPlainText());
        while (it.hasNext())
            set.insert(it.next().captured(0));
        m_docWords = QStringList(set.begin(), set.end());
        m_docWordsRevision = document()->revision();
    }
    return m_docWords;
}

void CodeEditor::updateCompletion()
{
    if (!m_wordCompletion || isReadOnly() || !m_extraCursors.isEmpty() || textCursor().hasSelection()) {
        hideCompletion();
        return;
    }
    const QString prefix = completionPrefix();
    if (prefix.size() < 2) {
        hideCompletion();
        return;
    }
    // La palabra que se está escribiendo (con lo que haya pegado detrás) no se sugiere a sí misma
    const QTextCursor cur = textCursor();
    const QString line = cur.block().text();
    int end = cur.positionInBlock();
    while (end < line.size() && isCompletionChar(line.at(end)))
        ++end;
    const QString current = line.mid(cur.positionInBlock() - prefix.size(), end - (cur.positionInBlock() - prefix.size()));

    QSet<QString> seen;
    QStringList items;
    auto add = [&](const QStringList &words) {
        for (const QString &w : words)
            if (w.size() > prefix.size() && w != current && w.startsWith(prefix, Qt::CaseInsensitive)
                && !seen.contains(w)) {
                seen.insert(w);
                items << w;
            }
    };
    if (m_completionSource)
        add(m_completionSource(prefix));
    // Si el documento tiene la palabra solo una vez y es la que se escribe, no cuenta
    QStringList docWords = documentWords();
    add(docWords);
    add(m_completionKeywords);
    if (items.isEmpty()) {
        hideCompletion();
        return;
    }
    // Orden alfabético (sin distinguir mayúsculas; a igualdad, la mayúscula primero)
    std::sort(items.begin(), items.end(), [](const QString &a, const QString &b) {
        const int c = QString::compare(a, b, Qt::CaseInsensitive);
        return c != 0 ? c < 0 : a < b;
    });
    if (items.size() > 200)
        items = items.mid(0, 200);

    if (!m_completion) {
        m_completion = new QListWidget(this);
        m_completion->setFocusPolicy(Qt::NoFocus);
        m_completion->setUniformItemSizes(true);
        m_completion->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_completion->setSelectionMode(QAbstractItemView::SingleSelection);
        const Theme::Colors &col = Theme::colors();
        m_completion->setStyleSheet(QStringLiteral(
            "QListWidget { background:%1; color:%2; border:1px solid %3; outline:0; }"
            "QListWidget::item { padding:2px 8px; }"
            "QListWidget::item:selected { background:%4; color:%2; }")
                                        .arg(col.backgroundAlt.name(), col.foreground.name(), col.border.name(),
                                             col.selection.name()));
        connect(m_completion, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
            m_completion->setCurrentItem(item);
            acceptCompletion();
        });
    }
    const QString selected = m_completion->isVisible() && m_completion->currentItem()
        ? m_completion->currentItem()->text()
        : QString();
    m_completion->clear();
    m_completion->addItems(items);
    const int keep = items.indexOf(selected);
    m_completion->setCurrentRow(keep >= 0 ? keep : 0);
    m_completion->setFont(font());

    // Tamaño y posición: debajo de la palabra (o encima si no cabe)
    const QFontMetrics fm(font());
    int widest = 0;
    for (const QString &w : std::as_const(items))
        widest = qMax(widest, fm.horizontalAdvance(w));
    const int rowHeight = qMax(m_completion->sizeHintForRow(0), fm.height() + 4);
    const int rows = qMin(int(items.size()), 10);
    const int w = qBound(120, widest + 40, 480);
    const int h = rows * rowHeight + 4;
    QTextCursor startCursor = cur;
    startCursor.setPosition(cur.position() - prefix.size());
    const QRect r = cursorRect(startCursor).translated(viewport()->pos());
    int x = qMin(r.left(), width() - w - 2);
    int y = r.bottom() + 2;
    if (y + h > height() && r.top() - h - 2 >= 0)
        y = r.top() - h - 2;
    m_completion->setGeometry(qMax(0, x), y, w, h);
    m_completion->show();
    m_completion->raise();
    m_completion->scrollToItem(m_completion->currentItem());
}

void CodeEditor::acceptCompletion()
{
    if (!isCompletionVisible() || !m_completion->currentItem())
        return;
    const QString word = m_completion->currentItem()->text();
    const QString prefix = completionPrefix();
    QTextCursor c = textCursor();
    c.beginEditBlock();
    c.movePosition(QTextCursor::Left, QTextCursor::KeepAnchor, int(prefix.size()));
    c.insertText(word);
    c.endEditBlock();
    setTextCursor(c);
    hideCompletion();
}

// Teclas de la lista: Tab / ↓ siguiente, Shift+Tab / ↑ anterior, Enter acepta, Esc cierra
bool CodeEditor::handleCompletionKey(QKeyEvent *e)
{
    if (!isCompletionVisible())
        return false;
    const auto mods = e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier);
    const int count = m_completion->count();
    auto step = [&](int delta) {
        m_completion->setCurrentRow((m_completion->currentRow() + delta + count) % count);
        m_completion->scrollToItem(m_completion->currentItem());
    };
    switch (e->key()) {
    case Qt::Key_Tab:
        if (mods == Qt::NoModifier) { step(+1); return true; }
        break;
    case Qt::Key_Backtab:
        if (mods == Qt::ShiftModifier || mods == Qt::NoModifier) { step(-1); return true; }
        break;
    case Qt::Key_Down:
        if (mods == Qt::NoModifier) { step(+1); return true; }
        break;
    case Qt::Key_Up:
        if (mods == Qt::NoModifier) { step(-1); return true; }
        break;
    case Qt::Key_PageDown:
        if (mods == Qt::NoModifier) { m_completion->setCurrentRow(qMin(count - 1, m_completion->currentRow() + 9)); return true; }
        break;
    case Qt::Key_PageUp:
        if (mods == Qt::NoModifier) { m_completion->setCurrentRow(qMax(0, m_completion->currentRow() - 9)); return true; }
        break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (mods == Qt::NoModifier) { acceptCompletion(); return true; }
        break;
    case Qt::Key_Escape:
        hideCompletion();
        return true;
    default:
        break;
    }
    return false;
}

void CodeEditor::keyPressEvent(QKeyEvent *e)
{
    if (handleCompletionKey(e))
        return;
    const bool wasVisible = isCompletionVisible();
    handleKeyPress(e);

    // Tras escribir una letra (o borrar con la lista abierta) se actualiza la lista; cualquier otra tecla la cierra
    const QString text = e->text();
    const bool plainCtrl = (e->modifiers() & Qt::ControlModifier) && !(e->modifiers() & Qt::AltModifier);
    const bool typedWordChar = !plainCtrl && text.size() == 1 && isCompletionChar(text.at(0));
    const bool erased = (e->key() == Qt::Key_Backspace || e->key() == Qt::Key_Delete) && wasVisible;
    if (typedWordChar || erased)
        updateCompletion();
    else if (!(e->key() == Qt::Key_Shift || e->key() == Qt::Key_Control || e->key() == Qt::Key_Alt
               || e->key() == Qt::Key_AltGr || e->key() == Qt::Key_Meta))
        hideCompletion();
}
