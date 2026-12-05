#include "FileDiffWidget.h"

#include "DiffHighlighter.h"
#include "FileViewer.h"
#include "Theme.h"

#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QPointer>
#include <QProcess>
#include <QTemporaryDir>
#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QResizeEvent>
#include <QShowEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBlock>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <functional>

QColor colorForChangeCode(QChar code)
{
    const Theme::Colors &c = Theme::colors();
    switch (code.toLatin1()) {
    case 'A':
    case '?': return c.added;
    case 'D':
    case 'U': return c.removed;
    case 'R': return c.type;
    default: return c.modified;
    }
}

QString describeChangeCode(QChar code)
{
    switch (code.toLatin1()) {
    case 'A': return QObject::tr("nuevo");
    case '?': return QObject::tr("sin seguimiento");
    case 'D': return QObject::tr("borrado");
    case 'R': return QObject::tr("renombrado");
    case 'T': return QObject::tr("cambio de tipo");
    case 'U': return QObject::tr("conflicto");
    default: return QObject::tr("modificado");
    }
}

// ---------------------------------------------------------------------------
// DiffTextView
// ---------------------------------------------------------------------------
namespace {

class DiffLineNumberArea : public QWidget
{
public:
    explicit DiffLineNumberArea(DiffTextView *view) : QWidget(view), m_view(view) {}

protected:
    void paintEvent(QPaintEvent *e) override { m_view->paintLineNumbers(e); }

private:
    DiffTextView *m_view;
};

} // namespace

DiffTextView::DiffTextView(QWidget *parent)
    : QPlainTextEdit(parent)
{
    m_lineNumbers = new DiffLineNumberArea(this);
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect &rect, int dy) {
        if (dy)
            m_lineNumbers->scroll(0, dy);
        else
            m_lineNumbers->update(0, rect.y(), m_lineNumbers->width(), rect.height());
    });
    setReadOnly(true);
    setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    setFrameShape(QFrame::NoFrame);
    setFont(Theme::editorFont());
    new DiffHighlighter(document());

    QPalette p = palette();
    p.setColor(QPalette::Base, Theme::colors().background);
    setPalette(p);
}

void DiffTextView::setDiffText(const QString &text)
{
    setPlainText(text);
    computeLineNumbers();
    fitHeight();
}

void DiffTextView::computeLineNumbers()
{
    static const QRegularExpression hunkHeader(QStringLiteral("^@@+ -(\\d+)(?:,\\d+)? \\+(\\d+)"));
    m_numbers.clear();
    int oldLine = 0, newLine = 0, highest = 1;
    bool inHunk = false;
    for (QTextBlock block = document()->firstBlock(); block.isValid(); block = block.next()) {
        const QString line = block.text();
        QPair<int, int> numbers(0, 0);
        if (line.startsWith(QLatin1String("@@"))) {
            const QRegularExpressionMatch m = hunkHeader.match(line);
            inHunk = m.hasMatch();
            if (inHunk) {
                oldLine = m.captured(1).toInt();
                newLine = m.captured(2).toInt();
            }
        } else if (inHunk && line.startsWith(QLatin1Char('-'))) {
            numbers.first = oldLine++;
        } else if (inHunk && line.startsWith(QLatin1Char('+'))) {
            numbers.second = newLine++;
        } else if (inHunk && (line.startsWith(QLatin1Char(' ')) || (line.isEmpty() && block.next().isValid()))) {
            numbers = {oldLine++, newLine++};
        } else if (line.startsWith(QLatin1String("diff ")) || line.startsWith(QLatin1String("--- "))) {
            inHunk = false;   // cabeceras de otro archivo
        }
        highest = qMax(highest, qMax(numbers.first, numbers.second));
        m_numbers.append(numbers);
    }
    m_digits = qMax(2, int(QString::number(highest).size()));
    setViewportMargins(numberColumnWidth() * 2 + 8, 0, 0, 0);
}

int DiffTextView::numberColumnWidth() const
{
    return fontMetrics().horizontalAdvance(QLatin1Char('9')) * m_digits + 10;
}

void DiffTextView::resizeEvent(QResizeEvent *e)
{
    QPlainTextEdit::resizeEvent(e);
    const QRect cr = contentsRect();
    m_lineNumbers->setGeometry(cr.left(), cr.top(), numberColumnWidth() * 2 + 8, cr.height());
}

void DiffTextView::paintLineNumbers(QPaintEvent *event)
{
    const Theme::Colors &c = Theme::colors();
    QPainter painter(m_lineNumbers);
    painter.fillRect(event->rect(), c.backgroundAlt);
    painter.setFont(font());
    const int column = numberColumnWidth();
    const int lineHeight = fontMetrics().height();

    QTextBlock block = firstVisibleBlock();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    while (block.isValid() && top <= event->rect().bottom()) {
        const int bottom = top + qRound(blockBoundingRect(block).height());
        const int index = block.blockNumber();
        if (block.isVisible() && bottom >= event->rect().top() && index < m_numbers.size()) {
            const QPair<int, int> &n = m_numbers.at(index);
            // Fondo de la fila como el del texto: verde para añadidas, rojo para borradas
            if (n.first && !n.second)
                painter.fillRect(0, top, m_lineNumbers->width(), bottom - top, c.removedBg);
            else if (n.second && !n.first)
                painter.fillRect(0, top, m_lineNumbers->width(), bottom - top, c.addedBg);
            painter.setPen(c.lineNumber);
            if (n.first)
                painter.drawText(0, top, column - 6, lineHeight, Qt::AlignRight, QString::number(n.first));
            if (n.second)
                painter.drawText(column, top, column - 6, lineHeight, Qt::AlignRight, QString::number(n.second));
        }
        block = block.next();
        top = bottom;
    }
    // Separador entre los números y el texto
    painter.setPen(c.border);
    painter.drawLine(m_lineNumbers->width() - 1, event->rect().top(), m_lineNumbers->width() - 1,
                     event->rect().bottom());
}

void DiffTextView::fitHeight()
{
    const int lines = qMax(1, document()->blockCount());
    const int h = lines * fontMetrics().lineSpacing() + int(document()->documentMargin() * 2) + 4
        + horizontalScrollBar()->sizeHint().height();
    setFixedHeight(h);
}

void DiffTextView::wheelEvent(QWheelEvent *e)
{
    // El desplazamiento vertical lo hace el panel exterior
    if (!(e->modifiers() & Qt::ShiftModifier) && e->angleDelta().x() == 0) {
        e->ignore();
        return;
    }
    QPlainTextEdit::wheelEvent(e);
}

void DiffTextView::contextMenuEvent(QContextMenuEvent *e)
{
    const bool hasSelection = textCursor().hasSelection();
    QMenu menu(this);
    QAction *copyAction = menu.addAction(tr("Copiar"), this, &QPlainTextEdit::copy);
    copyAction->setShortcut(QKeySequence::Copy);
    copyAction->setEnabled(hasSelection);
    menu.addAction(tr("Copiar sin marcas de diff"), this, [this] {
            QGuiApplication::clipboard()->setText(selectedCode());
        })->setEnabled(hasSelection);
    menu.addSeparator();
    QAction *selectAllAction = menu.addAction(tr("Seleccionar todo"), this, &QPlainTextEdit::selectAll);
    selectAllAction->setShortcut(QKeySequence::SelectAll);
    menu.exec(e->globalPos());
}

QString DiffTextView::selectedCode() const
{
    const QTextCursor cursor = textCursor();
    const bool startsMidLine = document()->findBlock(cursor.selectionStart()).position() != cursor.selectionStart();
    QStringList lines = cursor.selectedText().split(QChar::ParagraphSeparator);
    QStringList code;
    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines.at(i);
        if (i == 0 && startsMidLine) {
            code << line;
            continue;
        }
        if (line.startsWith(QLatin1String("@@")) || line.startsWith(QLatin1String("\\ ")))
            continue;
        if (line.startsWith(QLatin1Char('+')) || line.startsWith(QLatin1Char('-')) || line.startsWith(QLatin1Char(' ')))
            code << line.mid(1);
        else
            code << line;
    }
    return code.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// FileDiffWidget
// ---------------------------------------------------------------------------
namespace {

class ClickableHeader : public QWidget
{
public:
    ClickableHeader(std::function<void()> onClick, std::function<void(const QPoint &)> onMenu, QWidget *parent)
        : QWidget(parent), m_onClick(std::move(onClick)), m_onMenu(std::move(onMenu))
    {
        setCursor(Qt::PointingHandCursor);
        setAutoFillBackground(true);
        QPalette p = palette();
        p.setColor(QPalette::Window, Theme::colors().panel);
        setPalette(p);
    }

protected:
    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton)
            m_onClick();
    }
    void contextMenuEvent(QContextMenuEvent *e) override { m_onMenu(e->globalPos()); }

private:
    std::function<void()> m_onClick;
    std::function<void(const QPoint &)> m_onMenu;
};

// Diff con botones de hunk flotando arriba a la derecha (como Sublime Merge)
class HunkDiffPane : public QWidget
{
public:
    explicit HunkDiffPane(const QString &hunkText, QWidget *parent)
        : QWidget(parent)
        , m_view(new DiffTextView(this))
        , m_buttons(new QWidget(this))
    {
        m_view->setDiffText(hunkText);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(m_view);

        m_buttons->setAutoFillBackground(false);
        auto *stack = new QVBoxLayout(m_buttons);
        stack->setContentsMargins(0, 0, 0, 0);
        stack->setSpacing(3);
    }

    DiffTextView *view() const { return m_view; }
    QVBoxLayout *buttonLayout() const
    {
        return qobject_cast<QVBoxLayout *>(m_buttons->layout());
    }

    void placeButtons()
    {
        m_buttons->adjustSize();
        constexpr int pad = 6;
        m_buttons->move(qMax(0, width() - m_buttons->width() - pad), pad);
        m_buttons->raise();
    }

protected:
    void resizeEvent(QResizeEvent *e) override
    {
        QWidget::resizeEvent(e);
        placeButtons();
    }

    void showEvent(QShowEvent *e) override
    {
        QWidget::showEvent(e);
        placeButtons();
    }

private:
    DiffTextView *m_view;
    QWidget *m_buttons;
};

// Una versión del archivo en un visor: se extrae con git a un temporal y se abre
class VersionPane : public QWidget
{
public:
    VersionPane(const QString &title, FileViewer::Kind kind, QWidget *parent)
        : QWidget(parent), m_kind(kind)
    {
        const Theme::Colors &c = Theme::colors();
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        m_title = new QLabel(title, this);
        m_title->setTextFormat(Qt::RichText);
        m_title->setContentsMargins(8, 4, 8, 4);
        m_title->setAutoFillBackground(true);
        QPalette p = m_title->palette();
        p.setColor(QPalette::Window, c.panel);
        m_title->setPalette(p);
        layout->addWidget(m_title);
        m_status = new QLabel(this);
        m_status->setAlignment(Qt::AlignCenter);
        m_status->setWordWrap(true);
        QPalette sp = m_status->palette();
        sp.setColor(QPalette::WindowText, c.muted);
        m_status->setPalette(sp);
        layout->addWidget(m_status, 1);
        m_titleText = title;
    }

    void showMessage(const QString &text) { m_status->setText(text); }

    void openFile(const QString &path)
    {
        if (m_viewer)
            return;
        m_status->hide();
        m_viewer = FileViewer::create(m_kind, this);
        static_cast<QVBoxLayout *>(layout())->addWidget(m_viewer, 1);
        m_viewer->load(path, nullptr);
        m_title->setText(QStringLiteral("%1 <span style='color:%2'>· %3</span>")
                             .arg(m_titleText, Theme::colors().muted.name(),
                                  QLocale().formattedDataSize(QFileInfo(path).size(), 1,
                                                              QLocale::DataSizeTraditionalFormat)));
    }

    void closeViewer()
    {
        delete m_viewer;   // antes de borrar el temporal (en Windows no se puede si está abierto)
    }

private:
    FileViewer::Kind m_kind;
    QLabel *m_title;
    QLabel *m_status;
    QString m_titleText;
    QPointer<FileViewer> m_viewer;
};

// Antes y después, uno al lado del otro
class VersionComparison : public QWidget
{
public:
    VersionComparison(const GitRepository::FileChange &change, FileViewer::Kind kind, const QString &workdir,
                      const QString &oldRev, const QString &newRev, QWidget *parent)
        : QWidget(parent)
    {
        setFixedHeight(440);
        auto *layout = new QHBoxLayout(this);
        layout->setContentsMargins(28, 6, 8, 8);
        layout->setSpacing(8);
        const QString oldPath = change.oldPath.isEmpty() ? change.path : change.oldPath;
        const QString name = QFileInfo(change.path).fileName();
        auto describe = [](const QString &rev) {
            if (rev == FileDiffWidget::kWorkTree)
                return QObject::tr("directorio de trabajo");
            if (rev.isEmpty())
                return QObject::tr("preparado (índice)");
            return rev.size() > 12 ? rev.left(10) : rev;
        };
        auto addPane = [&](const QString &title, const QString &rev, const QString &path, const QString &tag,
                           bool isOld) {
            auto *pane = new VersionPane(QStringLiteral("<b>%1</b> · %2").arg(title, describe(rev).toHtmlEscaped()),
                                         kind, this);
            layout->addWidget(pane, 1);
            m_panes << pane;
            if (rev.isNull()) {
                pane->showMessage(isOld ? QObject::tr("El archivo no existía.") : QObject::tr("El archivo se ha borrado."));
                return;
            }
            if (rev == FileDiffWidget::kWorkTree) {
                pane->openFile(QDir(workdir).absoluteFilePath(path));
                return;
            }
            if (!m_temp.isValid()) {
                pane->showMessage(QObject::tr("No se pudo crear una carpeta temporal."));
                return;
            }
            // Mismo nombre y extensión: los visores eligen el formato por ella
            const QString dest = m_temp.filePath(tag + QLatin1Char('_') + name);
            pane->showMessage(QObject::tr("Cargando la versión…"));
            QProcess *p = GitRepository::exportVersion(workdir, rev, path, dest, this);
            if (!p) {
                pane->showMessage(QObject::tr("No se encontró git en el PATH"));
                return;
            }
            QPointer<VersionPane> guard(pane);
            QObject::connect(p, &QProcess::finished, this, [guard, dest, p](int code, QProcess::ExitStatus status) {
                if (!guard)
                    return;
                if (status == QProcess::NormalExit && code == 0)
                    guard->openFile(dest);
                else
                    guard->showMessage(QObject::tr("No se pudo obtener esta versión:\n%1")
                                           .arg(QString::fromUtf8(p->readAllStandardError()).trimmed()));
            });
            QObject::connect(p, &QProcess::errorOccurred, this, [guard](QProcess::ProcessError error) {
                if (guard && error == QProcess::FailedToStart)
                    guard->showMessage(QObject::tr("No se pudo ejecutar git"));
            });
        };
        addPane(QObject::tr("Antes"), oldRev, oldPath, QStringLiteral("antes"), true);
        addPane(QObject::tr("Después"), newRev, change.path, QStringLiteral("despues"), false);
    }

    ~VersionComparison() override
    {
        for (VersionPane *pane : std::as_const(m_panes))
            pane->closeViewer();
    }

private:
    QTemporaryDir m_temp;
    QList<VersionPane *> m_panes;
};

// Archivos que se comparan con los visores: binarios o punteros de Git LFS
bool wantsVisualComparison(const GitRepository::FileChange &change)
{
    if (FileViewer::kindFor(change.path) == FileViewer::Kind::None)
        return false;
    return change.binary || change.patch.isEmpty()
        || change.patch.contains(QLatin1String("git-lfs.github.com/spec"));
}

// Valor de la propiedad "change" que usa la hoja de estilo global (QLabel#diffCode)
const char *changeKind(QChar code)
{
    switch (code.toLatin1()) {
    case 'A':
    case '?': return "added";
    case 'D':
    case 'U': return "removed";
    case 'R': return "renamed";
    default: return "modified";
    }
}

} // namespace

FileDiffWidget::FileDiffWidget(const GitRepository::FileChange &change, QWidget *parent, HunkActions hunkActions)
    : QWidget(parent)
    , m_change(change)
    , m_hunkActions(hunkActions)
{
    const Theme::Colors &c = Theme::colors();

    auto *header = new ClickableHeader([this] { setExpanded(!m_expanded); },
                                       [this](const QPoint &pos) { Q_EMIT contextMenuRequested(pos); }, this);
    m_toggle = new QToolButton(header);
    m_toggle->setAutoRaise(true);
    m_toggle->setFixedWidth(22);
    m_toggle->setObjectName(QStringLiteral("diffToggle"));   // estilos en Theme::apply
    connect(m_toggle, &QToolButton::clicked, this, [this] { setExpanded(!m_expanded); });

    auto *code = new QLabel(QString(change.code == QLatin1Char('?') ? QLatin1Char('U') : change.code), header);
    code->setToolTip(describeChangeCode(change.code));
    code->setAlignment(Qt::AlignCenter);
    code->setFixedWidth(20);
    code->setObjectName(QStringLiteral("diffCode"));
    code->setProperty("change", QString::fromLatin1(changeKind(change.code)));

    QString pathText = change.path.toHtmlEscaped();
    const int slash = change.path.lastIndexOf(QLatin1Char('/'));
    if (slash > 0) {
        pathText = QStringLiteral("<span style='color:%1'>%2/</span>%3")
                       .arg(c.muted.name(), change.path.left(slash).toHtmlEscaped(),
                            change.path.mid(slash + 1).toHtmlEscaped());
    }
    if (change.code == QLatin1Char('R') && change.oldPath != change.path)
        pathText = QStringLiteral("<span style='color:%1'>%2 → </span>%3")
                       .arg(c.muted.name(), change.oldPath.toHtmlEscaped(), pathText);
    auto *path = new QLabel(pathText, header);
    path->setTextFormat(Qt::RichText);

    auto *stats = new QLabel(header);
    stats->setTextFormat(Qt::RichText);
    if (change.binary)
        stats->setText(tr("binario"));
    else
        stats->setText(QStringLiteral("<span style='color:%1'>+%2</span>&nbsp;&nbsp;<span style='color:%3'>−%4</span>")
                           .arg(c.added.name()).arg(change.additions).arg(c.removed.name()).arg(change.deletions));

    m_actions = new QHBoxLayout;
    m_actions->setSpacing(4);

    auto *hl = new QHBoxLayout(header);
    hl->setContentsMargins(4, 4, 8, 4);
    hl->addWidget(m_toggle);
    hl->addWidget(code);
    hl->addSpacing(6);
    hl->addWidget(path, 1);
    hl->addWidget(stats);
    hl->addSpacing(8);
    hl->addLayout(m_actions);

    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(0);
    m_layout->addWidget(header);

    const int patchLines = int(change.patch.count(QLatin1Char('\n')));
    setExpanded(patchLines < 400);
}

void FileDiffWidget::buildBody()
{
    const Theme::Colors &c = Theme::colors();
    const GitRepository::FileChange &change = m_change;
    m_body = new QWidget(this);
    auto *bl = new QVBoxLayout(m_body);
    bl->setContentsMargins(0, 0, 0, 0);
    if (m_hasVersions && wantsVisualComparison(change)) {
        // Imágenes, vídeo, audio, PDF, FBX…: las dos versiones en sus visores
        bl->addWidget(new VersionComparison(change, FileViewer::kindFor(change.path), m_workdir, m_oldRev, m_newRev,
                                            m_body));
    } else if (change.binary || change.patch.isEmpty()) {
        auto *msg = new QLabel(change.binary ? tr("Archivo binario: no se muestra el contenido.")
                                             : (change.truncated ? tr("Demasiados archivos: diff omitido.")
                                                                 : tr("Sin cambios de contenido.")),
                               m_body);
        msg->setContentsMargins(36, 8, 8, 8);
        QPalette p = msg->palette();
        p.setColor(QPalette::WindowText, c.muted);
        msg->setPalette(p);
        bl->addWidget(msg);
    } else {
        const QStringList hunks = GitRepository::splitPatchHunks(change.patch);
        if (m_hunkActions == HunkActions::None || hunks.isEmpty()) {
            auto *view = new DiffTextView(m_body);
            view->setDiffText(change.patch);
            bl->addWidget(view);
        } else {
            for (int i = 0; i < hunks.size(); ++i)
                bl->addWidget(makeHunkBlock(hunks.at(i), i));
        }
        if (change.truncated) {
            auto *more = new QLabel(tr("… diff recortado (archivo muy grande)"), m_body);
            more->setContentsMargins(36, 4, 8, 4);
            bl->addWidget(more);
        }
    }
    m_layout->addWidget(m_body);
    m_body->show();
}

void FileDiffWidget::showEvent(QShowEvent *e)
{
    QWidget::showEvent(e);
    if (m_expanded && !m_body)
        buildBody();
}

const QString FileDiffWidget::kWorkTree = QStringLiteral("\x01worktree");

void FileDiffWidget::setVersions(const QString &workdir, const QString &oldRev, const QString &newRev)
{
    m_workdir = workdir;
    const QChar code = m_change.code;
    // Nuevo o sin seguimiento: no hay versión anterior; borrado: no hay nueva
    m_oldRev = (code == QLatin1Char('A') || code == QLatin1Char('?')) ? QString() : oldRev;
    m_newRev = code == QLatin1Char('D') ? QString() : newRev;
    m_hasVersions = true;
}

QToolButton *FileDiffWidget::addAction(const QString &text, const QString &toolTip)
{
    auto *b = new QToolButton(this);
    b->setText(text);
    b->setToolTip(toolTip);
    m_actions->addWidget(b);
    return b;
}

void FileDiffWidget::setExpanded(bool expanded)
{
    m_expanded = expanded;
    if (m_body)
        m_body->setVisible(expanded);
    else if (expanded && isVisible())
        buildBody();
    m_toggle->setText(expanded ? QStringLiteral("▾") : QStringLiteral("▸"));
}

QWidget *FileDiffWidget::makeHunkBlock(const QString &hunkText, int index)
{
    auto *row = new QWidget(m_body);
    auto *outer = new QVBoxLayout(row);
    outer->setContentsMargins(28, 4, 8, 8);
    auto *pane = new HunkDiffPane(hunkText, row);
    outer->addWidget(pane);

    if (m_hunkActions != HunkActions::None) {
        auto addBtn = [&](const QString &text, const QString &tip, void (FileDiffWidget::*signal)(int)) {
            auto *b = new QToolButton(pane);
            b->setText(text);
            b->setToolTip(tip);
            b->setObjectName(QStringLiteral("hunkButton"));
            b->setAutoRaise(false);
            connect(b, &QToolButton::clicked, this, [this, index, signal] { (this->*signal)(index); });
            pane->buttonLayout()->addWidget(b);
        };
        if (m_hunkActions == HunkActions::Unstaged) {
            addBtn(tr("Descartar bloque"), tr("Descartar solo este bloque de cambios en el directorio de trabajo"),
                   &FileDiffWidget::hunkDiscardRequested);
            addBtn(tr("Preparar bloque"), tr("Preparar solo este bloque para el próximo commit"),
                   &FileDiffWidget::hunkStageRequested);
        } else {
            addBtn(tr("Descartar bloque"), tr("Descartar este bloque en el índice y en el directorio de trabajo"),
                   &FileDiffWidget::hunkDiscardRequested);
            addBtn(tr("Quitar bloque"), tr("Quitar solo este bloque de preparados"), &FileDiffWidget::hunkUnstageRequested);
        }
        pane->placeButtons();
    }
    return row;
}
