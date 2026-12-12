#include "RepositoryView.h"

#include "Profile.h"

#include "CommitGraph.h"
#include "FileDiffWidget.h"
#include "GitCommandPalette.h"
#include "RebaseHelper.h"
#include "Theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QFileDialog>
#include <QMenu>
#include <QMap>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSyntaxHighlighter>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDirIterator>
#include <QFileSystemWatcher>
#include <QInputDialog>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QUrl>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTextCursor>
#include <QThreadPool>
#include <QTime>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // CREATE_NO_WINDOW
#endif

#include <algorithm>
#include <functional>
#include <utility>

namespace {

constexpr int kFirstCommits = 200;   // el historial se carga por partes: estos al principio
constexpr int kMoreCommits = 500;    // y estos más cada vez que se llega al final

enum Roles {
    KindRole = Qt::UserRole + 1, // 0 = cambios actuales, 1 = commit
    IdRole,
    SummaryRole,
    AuthorRole,
    DateRole,
    LabelsRole,
    MergeRole,
    HeadRole,
    KeyRole,      // Archivos: clave del widget de diff
    TargetRole,   // Ubicaciones: commit destino
    RefKindRole,  // Ubicaciones: tipo de referencia
    FilePathRole, // Archivos: ruta relativa
    SectionRole,  // Archivos: staged / unstaged / untracked / commit
    SectionHeaderRole, // cabecera de sección (id) en la pestaña Archivos
    CodeRole,     // Archivos: código de estado
    RemoteRole,   // Ubicaciones: remoto de una rama remota ("origin")
    GraphRole,    // Commits: CommitGraph::Row de la fila
    BadgeRole,    // Ubicaciones: rama o commit de un submódulo / worktree
    ChangesRole,  // Ubicaciones: archivos con cambios (-1 = aún sin calcular)
    BadgeMutedRole, // Ubicaciones: la etiqueta es un aviso ("sin inicializar"), no una rama
    BaseTipRole,  // Ubicaciones: tooltip sin el estado calculado en segundo plano
    VisKeyRole,   // Ubicaciones: "heads:…", "remotes:…" o "tags:…" para ocultar la referencia
    HasEyeRole,   // Ubicaciones: la fila muestra el ojo de mostrar/ocultar
    HiddenRole,   // Ubicaciones: la referencia (o todo lo que contiene) está oculta
};

enum RefKind { RefNone, RefBranch, RefRemoteBranch, RefTag, RefStash, RefSubmodule, RefFolder, RefWorktree,
               RefOther };

QString formatDate(const QDateTime &dt)
{
    return QLocale().toString(dt, QStringLiteral("ddd d MMM yyyy, HH:mm"));
}

// Etiqueta que copia su texto al portapapeles con un click y lo confirma con un aviso flotante
class CopyOnClickLabel : public QLabel
{
public:
    CopyOnClickLabel(const QString &text, QWidget *parent)
        : QLabel(text, parent)
    {
        setCursor(Qt::PointingHandCursor);
        setToolTip(RepositoryView::tr("Click para copiar"));
    }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint())) {
            QApplication::clipboard()->setText(text());
            showCopiedBubble();
        }
        QLabel::mouseReleaseEvent(event);
    }

private:
    // Hijo de la ventana y no un QToolTip: los tooltips de nivel superior no siempre se muestran (p. ej. en Wayland)
    void showCopiedBubble()
    {
        QToolTip::hideText();
        delete m_bubble;
        QWidget *host = window();
        const Theme::Colors &c = Theme::colors();
        m_bubble = new QLabel(RepositoryView::tr("Copied"), host);
        m_bubble->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_bubble->setStyleSheet(QStringLiteral("QLabel { background: %1; color: %2; border-radius: 4px; padding: 2px 8px; }")
                                    .arg(c.accent.name(), c.background.name()));
        m_bubble->adjustSize();
        const QPoint anchor = mapTo(host, QPoint(width() / 2, 0));
        const int x = std::clamp(anchor.x() - m_bubble->width() / 2, 0, std::max(0, host->width() - m_bubble->width()));
        const int y = std::max(0, anchor.y() - m_bubble->height() - 4);
        m_bubble->move(x, y);
        m_bubble->raise();
        m_bubble->show();
        QTimer::singleShot(1200, m_bubble, &QObject::deleteLater);
    }

    QPointer<QLabel> m_bubble;
};

// ---------------------------------------------------------------------------
// Delegado de la lista de commits: línea de grafo, dos líneas de texto y etiquetas
// ---------------------------------------------------------------------------
class CommitDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override
    {
        return {200, option.fontMetrics.height() * 2 + 16};
    }

    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const Theme::Colors &c = Theme::colors();
        const QRect r = option.rect;
        const bool selected = option.state & QStyle::State_Selected;
        const bool hover = option.state & QStyle::State_MouseOver;
        const bool working = index.data(KindRole).toInt() == 0;
        const int row = index.row();
        const int rows = index.model()->rowCount();

        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        if (selected)
            p->fillRect(r, c.selection);
        else if (hover)
            p->fillRect(r, c.currentLine);

        const int cy = r.top() + r.height() / 2;
        const bool merge = index.data(MergeRole).toBool();
        const QVariant graphData = index.data(GraphRole);
        QColor nodeColor = c.accent;
        int x0 = r.left() + 34;
        if (graphData.isValid()) {
            const auto g = graphData.value<CommitGraph::Row>();
            nodeColor = laneColor(g.color);
            x0 = paintGraph(p, r, g, working, merge);
        } else {
            // Sin grafo (historial de un archivo): una sola línea
            const int gx = r.left() + 16;
            p->setPen(QPen(c.accent.darker(150), 2));
            p->drawLine(gx, row == 0 ? cy : r.top(), gx, row == rows - 1 ? cy : r.bottom() + 1);
            p->setPen(Qt::NoPen);
            p->setBrush(c.accent);
            p->drawEllipse(QPoint(gx, cy), merge ? 6 : 4, merge ? 6 : 4);
        }

        QFont base = option.font;
        const QFontMetrics fm(base);
        const int right = r.right() - 10;
        const int line1 = r.top() + 7;
        const int line2 = line1 + fm.height() + 2;

        // Línea 1: resumen + fecha
        const QString date = index.data(DateRole).toString();
        QFont small = base;
        small.setPointSizeF(base.pointSizeF() * 0.92);
        const QFontMetrics sfm(small);
        const int dateW = sfm.horizontalAdvance(date);
        QFont summaryFont = base;
        if (index.data(HeadRole).toBool() || working)
            summaryFont.setBold(true);
        p->setFont(summaryFont);
        p->setPen(c.foreground);
        const QString summary = QFontMetrics(summaryFont)
                                    .elidedText(index.data(SummaryRole).toString(), Qt::ElideRight,
                                                right - x0 - dateW - 12);
        p->drawText(QRect(x0, line1, right - x0, fm.height()), Qt::AlignLeft | Qt::AlignVCenter, summary);
        p->setFont(small);
        p->setPen(c.muted);
        p->drawText(QRect(x0, line1, right - x0, fm.height()), Qt::AlignRight | Qt::AlignVCenter, date);

        // Línea 2: etiquetas a la derecha, autor a la izquierda
        int badgeX = right;
        const QStringList labels = index.data(LabelsRole).toStringList();
        for (int i = labels.size() - 1; i >= 0; --i) {
            const bool isTag = labels.at(i).startsWith(QLatin1String("tag:"));
            const QString label = isTag ? QStringLiteral("◆ ") + labels.at(i).mid(4) : labels.at(i);
            const int w = sfm.horizontalAdvance(label) + 12;
            if (badgeX - w < x0 + 60)
                break;
            const QRect br(badgeX - w, line2 + 1, w, sfm.height() + 2);
            const bool isRemote = label.contains(QLatin1Char('/'));
            QColor bg = isTag ? c.preproc.darker(170) : (isRemote ? c.border.lighter(130) : nodeColor.darker(150));
            if (label == QLatin1String("HEAD"))
                bg = c.removed.darker(150);
            QPainterPath path;
            path.addRoundedRect(br, 3, 3);
            p->fillPath(path, bg);
            p->setPen(c.foreground);
            p->drawText(br, Qt::AlignCenter, label);
            badgeX -= w + 4;
        }
        QFont authorFont = small;
        authorFont.setItalic(true);
        p->setFont(authorFont);
        p->setPen(c.muted);
        const QString author = QFontMetrics(authorFont)
                                   .elidedText(index.data(AuthorRole).toString(), Qt::ElideRight, badgeX - x0 - 6);
        p->drawText(QRect(x0, line2, badgeX - x0, fm.height()), Qt::AlignLeft | Qt::AlignVCenter, author);
        p->restore();
    }

private:
    static constexpr int kGraphMargin = 6;
    static constexpr int kLaneWidth = 14;
    static constexpr int kMaxLanes = 12;   // más carriles se recortan para no tapar el texto

    static QColor laneColor(int index)
    {
        const Theme::Colors &c = Theme::colors();
        const QColor palette[] = {c.function, c.preproc, c.keyword, c.string, c.type, c.number, c.accent, c.removed};
        return palette[index % int(std::size(palette))];
    }

    // Dibuja los carriles y el nodo de la fila; devuelve la x donde empieza el texto
    static int paintGraph(QPainter *p, const QRect &r, const CommitGraph::Row &g, bool working, bool merge)
    {
        const Theme::Colors &c = Theme::colors();
        const int lanes = std::min(g.laneCount, kMaxLanes);
        const QRect area(r.left(), r.top(), kGraphMargin + lanes * kLaneWidth, r.height());
        auto laneX = [&](int lane) { return qreal(r.left() + kGraphMargin + lane * kLaneWidth + kLaneWidth / 2); };
        auto anchorY = [&](CommitGraph::Anchor a) {
            return a == CommitGraph::Top ? qreal(r.top())
                                         : a == CommitGraph::Center ? r.top() + r.height() / 2.0 : qreal(r.bottom() + 1);
        };

        p->save();
        p->setClipRect(area);
        p->setBrush(Qt::NoBrush);
        for (const CommitGraph::Edge &e : g.edges) {
            QPen pen(laneColor(e.color), 2);
            if (e.dashed)
                pen.setStyle(Qt::DashLine);
            p->setPen(pen);
            const QPointF a(laneX(e.fromLane), anchorY(e.from));
            const QPointF b(laneX(e.toLane), anchorY(e.to));
            if (e.fromLane == e.toLane) {
                p->drawLine(a, b);
            } else {
                // Curva suave entre carriles, vertical en los extremos
                QPainterPath path(a);
                const qreal midY = (a.y() + b.y()) / 2;
                path.cubicTo(a.x(), midY, b.x(), midY, b.x(), b.y());
                p->drawPath(path);
            }
        }

        const QPointF node(laneX(g.lane), r.top() + r.height() / 2.0);
        const QColor color = laneColor(g.color);
        if (working) {
            p->setPen(QPen(color, 2));
            p->setBrush(c.background);
            p->drawRoundedRect(QRectF(node.x() - 5, node.y() - 5, 10, 10), 2, 2);
        } else if (merge) {
            p->setPen(QPen(color, 2));
            p->setBrush(c.background);
            p->drawEllipse(node, 4.5, 4.5);
        } else {
            p->setPen(Qt::NoPen);
            p->setBrush(color);
            p->drawEllipse(node, 5, 5);
        }
        p->restore();
        return area.right() + 8;
    }
};

// Zona del ojo de mostrar/ocultar dentro de una fila de Ubicaciones (pintado y clics)
QRect eyeRect(const QRect &row)
{
    constexpr int kWidth = 18;
    return QRect(row.right() - kWidth - 4, row.top(), kWidth, row.height());
}

void paintEye(QPainter *p, const QRect &r, bool hidden, const QColor &color)
{
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    const QPointF c = QRectF(r).center();
    constexpr qreal kHalfWidth = 6.5;
    QPainterPath outline;
    outline.moveTo(c.x() - kHalfWidth, c.y());
    outline.quadTo(c.x(), c.y() - 7, c.x() + kHalfWidth, c.y());
    outline.quadTo(c.x(), c.y() + 7, c.x() - kHalfWidth, c.y());
    p->setPen(QPen(color, 1.2));
    p->setBrush(Qt::NoBrush);
    p->drawPath(outline);
    p->setPen(Qt::NoPen);
    p->setBrush(color);
    p->drawEllipse(c, 1.9, 1.9);
    if (hidden) {
        p->setPen(QPen(color, 1.4));
        p->drawLine(QPointF(c.x() - kHalfWidth + 1, c.y() + 5), QPointF(c.x() + kHalfWidth - 1, c.y() - 5));
    }
    p->restore();
}

// ---------------------------------------------------------------------------
// Delegado de Ubicaciones: rama y número de cambios a la derecha (submódulos, worktrees)
// y ojo de mostrar/ocultar en ramas, remotos y etiquetas
// ---------------------------------------------------------------------------
class LocationDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        if (index.data(HasEyeRole).toBool()) {
            paintWithEye(p, option, index);
            return;
        }
        const QString badge = index.data(BadgeRole).toString();
        const int changes = index.data(ChangesRole).toInt();
        if (badge.isEmpty() && changes <= 0) {
            QStyledItemDelegate::paint(p, option, index);
            return;
        }

        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        const QWidget *widget = opt.widget;
        QStyle *style = widget ? widget->style() : QApplication::style();
        const Theme::Colors &c = Theme::colors();

        QFont small = opt.font;
        if (small.pointSizeF() > 0)
            small.setPointSizeF(small.pointSizeF() * 0.92);
        const QFontMetrics sfm(small);
        const QFontMetrics fm(opt.font);
        constexpr int kPad = 5;
        constexpr int kGap = 4;
        constexpr int kMinBranch = 40;
        const int height = sfm.height() + 2;
        const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget);
        const int right = opt.rect.right() - 6;

        const QString count = changes > 0 ? QString::number(changes) : QString();
        const int countW = count.isEmpty() ? 0 : sfm.horizontalAdvance(count) + 2 * kPad;
        const int minName = std::min(fm.horizontalAdvance(opt.text), 60);
        const int room = right - textRect.left() - minName - 8 - countW - (countW ? kGap : 0);
        QString branch = badge;
        int branchW = 0;
        if (!branch.isEmpty()) {
            const int full = sfm.horizontalAdvance(branch) + 2 * kPad;
            if (full <= room) {
                branchW = full;
            } else if (room >= kMinBranch) {
                branch = sfm.elidedText(branch, Qt::ElideMiddle, room - 2 * kPad);
                branchW = sfm.horizontalAdvance(branch) + 2 * kPad;
            } else {
                branch.clear();
            }
        }
        const int badgesW = countW + branchW + (countW && branchW ? kGap : 0);
        opt.text = fm.elidedText(opt.text, Qt::ElideRight, std::max(0, right - badgesW - 8 - textRect.left()));
        style->drawControl(QStyle::CE_ItemViewItem, &opt, p, widget);

        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setFont(small);
        const int top = opt.rect.top() + (opt.rect.height() - height) / 2;
        int x = right;
        auto drawBadge = [&](const QString &text, int width, const QColor &bg, const QColor &fg) {
            x -= width;
            const QRect r(x, top, width, height);
            QPainterPath path;
            path.addRoundedRect(r, 3, 3);
            p->fillPath(path, bg);
            p->setPen(fg);
            p->drawText(r, Qt::AlignCenter, text);
            x -= kGap;
        };
        if (countW)
            drawBadge(count, countW, c.modified, c.background);
        if (branchW) {
            const bool muted = index.data(BadgeMutedRole).toBool();
            drawBadge(branch, branchW, muted ? c.panel : c.border.lighter(130), muted ? c.muted : c.foreground);
        }
        p->restore();
    }

private:
    void paintWithEye(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const
    {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        const QWidget *widget = opt.widget;
        QStyle *style = widget ? widget->style() : QApplication::style();
        const Theme::Colors &c = Theme::colors();
        const bool hidden = index.data(HiddenRole).toBool();
        const QRect eye = eyeRect(opt.rect);
        const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, widget);
        opt.text = QFontMetrics(opt.font).elidedText(opt.text, Qt::ElideRight,
                                                     std::max(0, eye.left() - 4 - textRect.left()));
        if (hidden) {
            opt.palette.setColor(QPalette::Text, c.muted);
            opt.palette.setColor(QPalette::HighlightedText, c.muted);
        }
        style->drawControl(QStyle::CE_ItemViewItem, &opt, p, widget);
        const bool hover = opt.state & QStyle::State_MouseOver;
        paintEye(p, eye, hidden, hover && !hidden ? c.foreground : c.muted);
    }
};

QLabel *mutedLabel(const QString &text, QWidget *parent)
{
    auto *l = new QLabel(text, parent);
    QPalette p = l->palette();
    p.setColor(QPalette::WindowText, Theme::colors().muted);
    l->setPalette(p);
    return l;
}

QWidget *sectionTitle(const QString &text, int count, QWidget *parent, QHBoxLayout **actions)
{
    auto *w = new QWidget(parent);
    w->setAutoFillBackground(true);
    QPalette p = w->palette();
    p.setColor(QPalette::Window, Theme::colors().backgroundAlt);
    w->setPalette(p);
    auto *l = new QHBoxLayout(w);
    l->setContentsMargins(10, 6, 10, 6);
    QString html = QStringLiteral("<b>%1</b>").arg(text.toHtmlEscaped());
    if (count >= 0)
        html += QStringLiteral("&nbsp;&nbsp;<span style='color:%1'>%2</span>").arg(Theme::colors().muted.name()).arg(count);
    auto *title = new QLabel(html, w);
    title->setTextFormat(Qt::RichText);
    l->addWidget(title, 1);
    *actions = l;
    return w;
}

// Cabecera de una sección de cambios: ▼/▶ + título + número; clic pliega o
// despliega y clic derecho abre el menú de la sección (como en Sublime Merge).
class SectionHeader : public QWidget
{
public:
    SectionHeader(const QString &text, int count, bool collapsed, QWidget *parent)
        : QWidget(parent)
    {
        setAutoFillBackground(true);
        QPalette p = palette();
        p.setColor(QPalette::Window, Theme::colors().backgroundAlt);
        setPalette(p);
        setCursor(Qt::PointingHandCursor);
        setObjectName(QStringLiteral("sectionHeader"));
        layout = new QHBoxLayout(this);
        layout->setContentsMargins(10, 6, 10, 6);
        auto *title = new QLabel(QStringLiteral("<span style='color:%1'>%2</span>&nbsp;&nbsp;<b>%3</b>"
                                                "&nbsp;&nbsp;<span style='color:%1'>(%4)</span>")
                                     .arg(Theme::colors().muted.name(),
                                          collapsed ? QStringLiteral("&#9654;") : QStringLiteral("&#9660;"),
                                          text.toUpper().toHtmlEscaped())
                                     .arg(count),
                                 this);
        title->setTextFormat(Qt::RichText);
        layout->addWidget(title, 1);
    }

    QHBoxLayout *layout = nullptr;
    std::function<void()> onToggle;
    std::function<void(const QPoint &)> onMenu;

protected:
    void mousePressEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && onToggle)
            onToggle();
        else if (e->button() == Qt::RightButton && onMenu)
            onMenu(e->globalPosition().toPoint());
    }
};

} // namespace

// ---------------------------------------------------------------------------
// Construcción
// ---------------------------------------------------------------------------
RepositoryView::RepositoryView(QWidget *parent)
    : QWidget(parent)
{
    buildUi();
    m_gitWatcher = new QFileSystemWatcher(this);
    m_gitWatchTimer = new QTimer(this);
    m_gitWatchTimer->setSingleShot(true);
    m_gitWatchTimer->setInterval(500);   // git escribe varios archivos (y .lock) por operación
    connect(m_gitWatcher, &QFileSystemWatcher::directoryChanged, m_gitWatchTimer, qOverload<>(&QTimer::start));
    connect(m_gitWatchTimer, &QTimer::timeout, this, &RepositoryView::onRepositoryChanged);
}

void RepositoryView::buildUi()
{
    const Theme::Colors &c = Theme::colors();

    // --- Barra superior -------------------------------------------------------
    auto *toggleSidebar = new QToolButton(this);
    toggleSidebar->setText(QStringLiteral("◧"));
    toggleSidebar->setToolTip(tr("Mostrar u ocultar ubicaciones"));
    toggleSidebar->setCheckable(true);
    toggleSidebar->setChecked(true);

    m_branchLabel = new QLabel(this);
    m_branchLabel->setAlignment(Qt::AlignCenter);
    m_branchLabel->setMinimumWidth(260);
    m_branchLabel->setStyleSheet(QStringLiteral("background:%1; border:1px solid %2; border-radius:3px; padding:4px 16px;")
                                     .arg(c.background.name(), c.border.name()));

    auto *openInEditor = new QToolButton(this);
    openInEditor->setText(tr("Abrir en el editor"));
    openInEditor->setToolTip(tr("Abre la carpeta del repositorio en el modo editor"));
    connect(openInEditor, &QToolButton::clicked, this, [this] { Q_EMIT openFolderRequested(m_repo.workdir()); });

    auto *openInTerminal = new QToolButton(this);
    openInTerminal->setText(tr("Abrir en terminal"));
    openInTerminal->setToolTip(tr("Abre una terminal en la carpeta del repositorio"));
    connect(openInTerminal, &QToolButton::clicked, this, [this] { Q_EMIT openTerminalRequested(m_repo.workdir()); });

    auto *refresh = new QToolButton(this);
    refresh->setText(QStringLiteral("⟳"));
    refresh->setToolTip(tr("Actualizar (F5)"));
    connect(refresh, &QToolButton::clicked, this, &RepositoryView::forceFullReload);

    auto *toolbar = new QWidget(this);
    toolbar->setAutoFillBackground(true);
    {
        QPalette p = toolbar->palette();
        p.setColor(QPalette::Window, c.panel);
        toolbar->setPalette(p);
    }
    auto *tl = new QHBoxLayout(toolbar);
    tl->setContentsMargins(8, 6, 8, 6);
    tl->addWidget(toggleSidebar);
    tl->addStretch(1);
    tl->addWidget(m_branchLabel);
    tl->addStretch(1);
    tl->addWidget(openInTerminal);
    tl->addWidget(openInEditor);
    tl->addWidget(refresh);
    tl->addSpacing(12);
    tl->addWidget(buildRemoteButtons(toolbar));

    // --- Barra de progreso / resultado de las operaciones remotas ---
    m_outputBar = new QWidget(this);
    m_outputBar->setAutoFillBackground(true);
    m_outputLabel = new QLabel(m_outputBar);
    m_outputLabel->setTextFormat(Qt::RichText);
    m_outputLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_outputDetails = new QToolButton(m_outputBar);
    m_outputDetails->setText(tr("Ver salida"));
    connect(m_outputDetails, &QToolButton::clicked, this, &RepositoryView::showCommandOutput);
    auto *closeOutput = new QToolButton(m_outputBar);
    closeOutput->setText(QStringLiteral("✕"));
    closeOutput->setAutoRaise(true);
    connect(closeOutput, &QToolButton::clicked, m_outputBar, &QWidget::hide);
    auto *ol = new QHBoxLayout(m_outputBar);
    ol->setContentsMargins(12, 5, 8, 5);
    ol->addWidget(m_outputLabel, 1);
    ol->addWidget(m_outputDetails);
    ol->addWidget(closeOutput);
    m_outputBar->hide();

    // --- 1) Ubicaciones -------------------------------------------------------
    m_locations = new QTreeWidget(this);
    m_locations->setHeaderHidden(true);
    m_locations->setColumnCount(1);
    m_locations->setIndentation(12);
    m_locations->setUniformRowHeights(true);
    m_locations->setItemDelegate(new LocationDelegate(m_locations));
    m_locations->setMouseTracking(true);
    m_locations->viewport()->installEventFilter(this);
    m_locations->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_locations, &QTreeWidget::itemClicked, this,
            [this](QTreeWidgetItem *item, int) { onLocationClicked(item); });
    connect(m_locations, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item, int) { onLocationDoubleClicked(item); });
    connect(m_locations, &QTreeWidget::customContextMenuRequested, this, &RepositoryView::showLocationMenu);

    m_sidebar = new QWidget(this);
    auto *sl = new QVBoxLayout(m_sidebar);
    sl->setContentsMargins(0, 0, 0, 0);
    sl->setSpacing(0);
    auto *locTitle = new QLabel(tr("Ubicaciones"), m_sidebar);
    locTitle->setAlignment(Qt::AlignCenter);
    locTitle->setObjectName(QStringLiteral("paneTitle"));
    sl->addWidget(locTitle);
    sl->addWidget(m_locations, 1);
    connect(toggleSidebar, &QToolButton::toggled, m_sidebar, &QWidget::setVisible);

    // --- 2) Commits / Archivos -------------------------------------------------
    m_commits = new QListWidget(this);
    m_commits->setObjectName(QStringLiteral("commitList"));
    m_commits->setItemDelegate(new CommitDelegate(m_commits));
    m_commits->setMouseTracking(true);
    m_commits->setUniformItemSizes(true);
    m_commits->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_commits->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_commits, &QListWidget::customContextMenuRequested, this, &RepositoryView::showCommitMenu);
    // Al acercarse al final del historial se cargan más commits (sin mover la vista)
    connect(m_commits->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        QScrollBar *bar = m_commits->verticalScrollBar();
        if (m_historyComplete || m_loadingMoreCommits || bar->maximum() == 0 || value < bar->maximum() - 3 * 30)
            return;
        m_loadingMoreCommits = true;
        QTimer::singleShot(0, this, [this] {
            const int scroll = m_commits->verticalScrollBar()->value();
            m_commitLimit += kMoreCommits;
            reloadCommits(false);   // el detalle (cambios o commit) no cambia
            m_commits->verticalScrollBar()->setValue(scroll);
            m_loadingMoreCommits = false;
        });
    });
    connect(m_commits, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (!item)
            return;
        m_workingSelected = item->data(KindRole).toInt() == 0;
        m_selectedCommit = item->data(IdRole).toString();
        showSelection();
        if (m_workingSelected)
            reload();   // pudieron cambiar mientras se veía un commit (en segundo plano)
    });

    m_groupByFolder = QSettings().value(QStringLiteral("git/groupFilesByFolder"), true).toBool();
    m_files = new QListWidget(this);
    m_files->setObjectName(QStringLiteral("fileList"));
    m_files->setUniformItemSizes(true);
    m_files->setSelectionMode(QAbstractItemView::ExtendedSelection); // Ctrl+clic y Shift+clic
    m_files->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_files, &QListWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        QListWidgetItem *item = m_files->itemAt(pos);
        const QString section = item ? item->data(SectionHeaderRole).toString() : QString();
        if (!section.isEmpty()) {
            showSectionMenu(section, m_files->viewport()->mapToGlobal(pos));
            return;
        }
        if (item && item->data(KindRole).toString() == QLatin1String("folder")) {
            showFolderMenu(item, m_files->viewport()->mapToGlobal(pos));
            return;
        }
        if (item && !selectedFiles().isEmpty()) {
            showFileMenu(m_files->viewport()->mapToGlobal(pos));
            return;
        }
        // Zona vacía: cómo se muestra la lista
        QMenu menu(this);
        QAction *group = menu.addAction(tr("Agrupar por carpeta"));
        group->setCheckable(true);
        group->setChecked(m_groupByFolder);
        connect(group, &QAction::toggled, this, &RepositoryView::setGroupByFolder);
        menu.exec(m_files->viewport()->mapToGlobal(pos));
    });
    for (int key : {int(Qt::Key_Return), int(Qt::Key_Enter)}) {
        auto *sc = new QShortcut(QKeySequence(Qt::SHIFT | key), m_files);
        sc->setContext(Qt::WidgetShortcut);
        connect(sc, &QShortcut::activated, this, &RepositoryView::toggleStageSelected);
    }
    connect(m_files, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        const QString section = item->data(SectionHeaderRole).toString();
        if (!section.isEmpty()) {
            toggleSection(section);
            return;
        }
        if (item->data(KindRole).toString() == QLatin1String("folder")) {
            toggleFolder(item);
            return;
        }
        const QString key = item->data(KeyRole).toString();
        if (!key.isEmpty())
            scrollToFile(key);
    });
    // Con las flechas el detalle sigue al archivo actual (los clics ya los atiende itemClicked)
    connect(m_files, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *item) {
        if (!item || !m_files->hasFocus() || QApplication::mouseButtons() != Qt::NoButton)
            return;
        const QString key = item->data(KeyRole).toString();
        if (!key.isEmpty())
            scrollToFile(key);
    });

    m_middleTabs = new QTabWidget(this);
    m_middleTabs->setDocumentMode(true);
    m_middleTabs->tabBar()->setExpanding(true);
    m_middleTabs->addTab(m_commits, tr("Commits"));
    m_middleTabs->addTab(m_files, tr("Archivos"));

    // --- 3) Detalle ------------------------------------------------------------
    m_detail = new QScrollArea(this);
    m_detail->setWidgetResizable(true);
    m_detail->setFrameShape(QFrame::NoFrame);
    m_detail->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    connect(m_detail->verticalScrollBar(), &QScrollBar::valueChanged, this, &RepositoryView::queueMaterializeSlots);
    connect(m_detail->verticalScrollBar(), &QScrollBar::rangeChanged, this, &RepositoryView::queueMaterializeSlots);
    m_detailPane = new QWidget(this);
    auto *paneLayout = new QVBoxLayout(m_detailPane);
    paneLayout->setContentsMargins(0, 0, 0, 0);
    paneLayout->setSpacing(0);
    paneLayout->addWidget(m_detail, 1);

    // --- 4) Logs (comandos git y acciones de esta vista) ---------------------
    m_logPanel = new QWidget(this);
    auto *logHeader = new QWidget(m_logPanel);
    logHeader->setAutoFillBackground(true);
    {
        QPalette p = logHeader->palette();
        p.setColor(QPalette::Window, c.panel);
        logHeader->setPalette(p);
    }
    auto *logTitle = new QLabel(tr("Logs de Git"), logHeader);
    auto *clearLog = new QToolButton(logHeader);
    clearLog->setText(tr("Limpiar"));
    clearLog->setAutoRaise(true);
    auto *closeLog = new QToolButton(logHeader);
    closeLog->setText(QStringLiteral("✕"));
    closeLog->setToolTip(tr("Ocultar los logs de Git"));
    closeLog->setAutoRaise(true);
    connect(closeLog, &QToolButton::clicked, this, &RepositoryView::logCloseRequested);
    auto *lhl = new QHBoxLayout(logHeader);
    lhl->setContentsMargins(10, 4, 4, 4);
    lhl->addWidget(logTitle, 1);
    lhl->addWidget(clearLog);
    lhl->addWidget(closeLog);
    m_logView = new QPlainTextEdit(m_logPanel);
    m_logView->setReadOnly(true);
    m_logView->setFont(Theme::editorFont());
    m_logView->setMaximumBlockCount(5000);
    m_logView->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_logView->setFrameShape(QFrame::NoFrame);
    m_logView->setPlaceholderText(tr("Aquí aparecen los comandos git y las acciones hechas en este repositorio."));
    connect(clearLog, &QToolButton::clicked, m_logView, &QPlainTextEdit::clear);
    auto *lpl = new QVBoxLayout(m_logPanel);
    lpl->setContentsMargins(0, 0, 0, 0);
    lpl->setSpacing(0);
    lpl->addWidget(logHeader);
    lpl->addWidget(m_logView, 1);
    m_logPanel->hide();

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter = splitter;
    splitter->addWidget(m_sidebar);
    splitter->addWidget(m_middleTabs);
    splitter->addWidget(m_detailPane);
    splitter->addWidget(m_logPanel);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 0);
    splitter->setStretchFactor(2, 1);
    splitter->setStretchFactor(3, 0);
    splitter->setSizes({230, 400, 900, 420});
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(1);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(toolbar);
    layout->addWidget(m_outputBar);
    layout->addWidget(splitter, 1);
}

bool RepositoryView::open(const QString &path, QString *error)
{
    if (!m_repo.open(path)) {
        if (error)
            *error = m_repo.lastError();
        return false;
    }
    loadHiddenRefs();
    watchRepository();
    reload();
    return true;
}

void RepositoryView::setLogVisible(bool visible)
{
    if (m_logPanel->isVisibleTo(this) == visible)
        return;
    m_logPanel->setVisible(visible);
    if (!visible)
        return;
    // Primera vez (o ancho mínimo): un ancho cómodo quitándoselo al detalle
    QList<int> sizes = m_splitter->sizes();
    if (sizes.size() == 4 && sizes[3] < 300) {
        const int want = 420 - sizes[3];
        sizes[2] = qMax(300, sizes[2] - want);
        sizes[3] = 420;
        m_splitter->setSizes(sizes);
    }
    QScrollBar *bar = m_logView->verticalScrollBar();
    bar->setValue(bar->maximum());
}

void RepositoryView::applyDefaultSplitterSizes()
{
    // Una pestaña en segundo plano se maqueta primero con un tamaño mínimo: si los paneles con
    // stretch 0 se encogen entonces, ya no recuperan su ancho al crecer la ventana
    if (m_defaultSizesApplied || !isVisible())
        return;
    const int total = m_splitter->width() - m_splitter->handleWidth() * (m_splitter->count() - 1);
    if (total < 600)
        return;
    const int log = m_logPanel->isVisibleTo(this) ? 420 : 0;
    const int sidebar = qMax(230, total * 19 / 100);
    const int middle = qMax(320, total * 23 / 100);
    const int detail = qMax(300, total - sidebar - middle - log);
    m_splitter->setSizes({sidebar, middle, detail, log});
    m_defaultSizesApplied = true;
}

void RepositoryView::appendLog(const QString &text)
{
    if (text.isEmpty())
        return;
    if (m_logView->document()->isEmpty() && text.startsWith(QLatin1Char('\n'))) {
        appendLog(text.mid(1));
        return;
    }
    QScrollBar *bar = m_logView->verticalScrollBar();
    const bool atBottom = bar->value() >= bar->maximum() - 4;
    QTextCursor cursor(m_logView->document());
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(text);
    if (atBottom)
        bar->setValue(bar->maximum());
}

void RepositoryView::watchRepository()
{
    // Carpetas y no archivos: git escribe en un .lock y lo renombra, y eso rompe la vigilancia de un archivo
    const QString gitDir = m_repo.gitDir();
    const QString commonDir = m_repo.commonDir();
    if (gitDir.isEmpty())
        return;
    QStringList wanted{gitDir, commonDir, commonDir + QStringLiteral("/refs")};
    const QString heads = commonDir + QStringLiteral("/refs/heads");
    wanted << heads;
    QDirIterator it(heads, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext())
        wanted << it.next();   // ramas como feature/AutoMutable

    const QStringList watched = m_gitWatcher->directories();
    QStringList add;
    for (const QString &dir : std::as_const(wanted))
        if (!watched.contains(dir) && !add.contains(dir) && QFileInfo(dir).isDir())
            add << dir;
    if (!add.isEmpty())
        m_gitWatcher->addPaths(add);
}

QString RepositoryView::refsStateKey() const
{
    QStringList parts{m_repo.branchName(), m_repo.headCommitId()};
    const QHash<QString, QStringList> labels = m_repo.refLabels();
    QStringList refs;
    for (auto it = labels.cbegin(); it != labels.cend(); ++it)
        refs << it.key() + QLatin1Char('=') + QStringList(it.value()).join(QLatin1Char(','));
    refs.sort();
    parts << refs.join(QLatin1Char(';'));
    QStringList hidden(m_hiddenRefs.cbegin(), m_hiddenRefs.cend());
    hidden.sort();
    parts << hidden.join(QLatin1Char(','));
    // Los stashes no tienen etiqueta en el historial: su lista se mira en el reflog
    const QFileInfo stash(QDir(m_repo.gitDir()).filePath(QStringLiteral("logs/refs/stash")));
    parts << QString::number(stash.exists() ? stash.size() : -1);
    return parts.join(QLatin1Char('\n'));
}

QString RepositoryView::repositoryStateKey() const
{
    // Sin la fecha del índice: git status lo reescribe (guarda fechas) sin cambiar nada.
    // La firma de lo preparado no lee el disco ni genera parches.
    QStringList parts{m_repo.branchName(), m_repo.headCommitId()};
    const QHash<QString, QStringList> labels = m_repo.refLabels();
    QStringList refs;
    for (auto it = labels.cbegin(); it != labels.cend(); ++it)
        refs << it.key() + QLatin1Char('=') + QStringList(it.value()).join(QLatin1Char(','));
    refs.sort();
    parts << refs.join(QLatin1Char(';'));
    parts << m_repo.stagedSignature();
    return parts.join(QLatin1Char('\n'));
}

void RepositoryView::onRepositoryChanged()
{
    if (!m_repo.isOpen())
        return;
    watchRepository();
    // Un comando git de esta vista en curso: finishCommand() ya recarga al terminar
    if (isBusy())
        return;
    if (!isVisible()) {
        m_reloadPending = true;
        return;
    }
    // Reconstruir el formulario mientras se escribe el mensaje movería el cursor
    QWidget *focus = QApplication::focusWidget();
    if (focus && focus->property("batcodeCommitBox").toBool() && isAncestorOf(focus)) {
        m_gitWatchTimer->start();
        return;
    }
    // El propio "git status" de la carga reescribe .git/index (guarda fechas): si el índice y
    // las refs siguen como al terminar la última carga, el aviso era nuestro y no se recarga
    // (si no, cada carga provocaba otra, una vez por segundo, sin fin)
    if (m_loading) {   // se decide cuando termine la carga en curso
        m_gitWatchTimer->start();
        return;
    }
    if (indexStamp() == m_indexStamp && refsStateKey() == m_refsKey)
        return;
    // En segundo plano; si al final no cambió nada, no se redibuja
    reload();
}

QString RepositoryView::indexStamp() const
{
    const QFileInfo index(QDir(m_repo.gitDir()).filePath(QStringLiteral("index")));
    return QStringLiteral("%1:%2").arg(index.lastModified().toMSecsSinceEpoch()).arg(index.size());
}

// ---------------------------------------------------------------------------
// Carga de datos
// ---------------------------------------------------------------------------
void RepositoryView::reload()
{
    if (!m_repo.isOpen())
        return;
    // Oculta (otra pestaña, modo Editor): se recarga al mostrarse
    if (!isVisible()) {
        m_reloadPending = true;
        return;
    }
    m_reloadPending = false;
    m_branchLabel->setToolTip(m_repo.workdir());
    if (isBusy())
        return;   // pull, merge… en curso: al terminar ya se recarga (y así no se pisan el índice)
    if (m_loading) {
        m_reloadAgain = true;   // al terminar la actual se lanza otra
        return;
    }
    startLoad();
}

// El estado (git status + parches) se calcula en otro hilo: la ventana sigue respondiendo
void RepositoryView::startLoad()
{
    m_loading = true;
    m_branchLabel->setText(QStringLiteral("⎇  %1   ·   %2").arg(m_repo.branchName(), tr("actualizando…")));
    const std::shared_ptr<GitRepository> repo = m_loaderRepo;
    const QString path = m_repo.workdir();
    const QPointer<RepositoryView> self(this);
    QThreadPool::globalInstance()->start([repo, path, self] {
        BATCODE_PROFILE("vista.carga_en_segundo_plano", path);
        auto staged = std::make_shared<QList<GitRepository::FileChange>>();
        auto unstaged = std::make_shared<QList<GitRepository::FileChange>>();
        if (repo->isOpen() || repo->open(path))
            repo->loadWorkingState(staged.get(), unstaged.get());
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, staged, unstaged] {
            if (self)
                self->finishLoad(std::move(*staged), std::move(*unstaged));
        }, Qt::QueuedConnection);
    });
}

QString RepositoryView::workingContentKey() const
{
    QStringList parts;
    parts.reserve(m_stagedChanges.size() + m_unstagedChanges.size() + 1);
    auto add = [&parts](const QList<GitRepository::FileChange> &list, QChar section) {
        for (const auto &f : list)
            parts << QStringLiteral("%1%2%3>%4:%5/%6/%7").arg(section).arg(f.code).arg(f.oldPath, f.path)
                         .arg(f.additions).arg(f.deletions).arg(qHash(f.patch));
    };
    add(m_stagedChanges, QLatin1Char('s'));
    add(m_unstagedChanges, QLatin1Char('u'));
    return parts.join(QLatin1Char('\n'));
}

void RepositoryView::finishLoad(QList<GitRepository::FileChange> staged, QList<GitRepository::FileChange> unstaged)
{
    BATCODE_PROFILE("vista.aplicar_carga", m_repo.workdir());
    m_loading = false;
    m_indexStamp = indexStamp();
    m_stagedChanges = std::move(staged);
    m_unstagedChanges = std::move(unstaged);
    m_branchLabel->setText(QStringLiteral("⎇  ") + m_repo.branchName());
    watchRepository();
    // Ramas, etiquetas, stashes e historial (1000 commits y su grafo) solo si cambiaron
    const QString refs = refsStateKey();
    const QString content = workingContentKey();
    if (m_fullReloadNeeded || refs != m_refsKey || m_commits->count() == 0) {
        m_fullReloadNeeded = false;
        m_refsKey = refs;
        m_workingContentKey = content;
        reloadLocations();
        reloadCommits();
    } else if (content != m_workingContentKey) {
        // Solo se redibuja si algo cambió (si no, ni parpadeos ni vídeos cortados)
        m_workingContentKey = content;
        updateWorkingItem();
        if (m_workingSelected)
            showWorkingDirectory();
    }
    updateRemoteButtons();
    if (m_reloadAgain) {
        m_reloadAgain = false;
        QTimer::singleShot(0, this, &RepositoryView::reload);
    }
}

void RepositoryView::forceFullReload()
{
    m_fullReloadNeeded = true;
    reload();
}

// Texto de la fila "cambios actuales" del historial
void RepositoryView::updateWorkingItem()
{
    QListWidgetItem *working = m_commits->count() ? m_commits->item(0) : nullptr;
    if (!working || working->data(KindRole).toInt() != 0)
        return;
    int untracked = 0;
    for (const auto &f : std::as_const(m_unstagedChanges))
        if (f.code == QLatin1Char('?'))
            ++untracked;
    const int unstaged = int(m_unstagedChanges.size()) - untracked;
    QStringList parts;
    if (!m_stagedChanges.isEmpty())
        parts << tr("%1 preparado(s)").arg(m_stagedChanges.size());
    if (unstaged > 0)
        parts << tr("%1 sin preparar").arg(unstaged);
    if (untracked > 0)
        parts << tr("%1 sin seguimiento").arg(untracked);
    working->setData(SummaryRole, parts.isEmpty() ? tr("Sin cambios") : parts.join(QStringLiteral(", ")));
    working->setData(AuthorRole, parts.isEmpty() ? tr("Directorio de trabajo limpio") : tr("Confirmar cambios"));
}

void RepositoryView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (!m_defaultSizesApplied)
        QTimer::singleShot(0, this, &RepositoryView::applyDefaultSplitterSizes);
    // Diferido: quien la muestra suele llamar a reload() justo después (cambio de pestaña o de modo)
    if (m_reloadPending)
        QTimer::singleShot(0, this, [this] {
            if (m_reloadPending)
                reload();
        });
}

void RepositoryView::loadWorkingChanges()
{
    BATCODE_PROFILE("vista.cargar_cambios");
    m_repo.loadWorkingState(&m_stagedChanges, &m_unstagedChanges);
}

void RepositoryView::reloadLocations()
{
    BATCODE_PROFILE("vista.ubicaciones");
    // Recuerda qué grupos y carpetas de ramas estaban expandidos
    QSet<QString> expanded;
    QSet<QString> knownFolders;
    for (QTreeWidgetItemIterator it(m_locations); *it; ++it) {
        const QString id = (*it)->data(0, IdRole).toString();
        if ((*it)->data(0, RefKindRole).toInt() == RefFolder)
            knownFolders.insert(id);
        if ((*it)->isExpanded())
            expanded.insert(id);
    }
    const bool first = m_locations->topLevelItemCount() == 0;

    m_locations->clear();
    const GitRepository::Locations loc = m_repo.locations();

    auto group = [&](const QString &id, const QString &title, int count) {
        auto *g = new QTreeWidgetItem(m_locations, {QStringLiteral("%1 (%2)").arg(title.toUpper()).arg(count)});
        g->setData(0, IdRole, id);
        QFont f = g->font(0);
        f.setBold(true);
        g->setFont(0, f);
        g->setForeground(0, Theme::colors().muted);
        g->setExpanded(first ? id == QLatin1String("branches") : expanded.contains(id));
        if (count > 0 && (id == QLatin1String("branches") || id == QLatin1String("remotes")
                          || id == QLatin1String("tags")))
            g->setData(0, HasEyeRole, true);
        return g;
    };
    auto withEye = [](QTreeWidgetItem *it, const QString &key) {
        it->setData(0, VisKeyRole, key);
        it->setData(0, HasEyeRole, true);
    };
    auto child = [](QTreeWidgetItem *parent, const QString &text, const QString &target, RefKind kind) {
        auto *it = new QTreeWidgetItem(parent, {text});
        it->setData(0, TargetRole, target);
        it->setData(0, RefKindRole, int(kind));
        it->setData(0, IdRole, text);
        return it;
    };

    // "feature/login" se muestra como "login" dentro de la carpeta "feature". Las carpetas nuevas
    // empiezan plegadas salvo la que contiene la rama actual.
    auto sortedRefs = [](QList<GitRepository::RefInfo> refs) {
        std::sort(refs.begin(), refs.end(), [](const auto &a, const auto &b) {
            return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
        });
        return refs;
    };
    auto placeInFolders = [&](QTreeWidgetItem *root, const QString &rootId, const QString &relativeName,
                              bool containsHead) {
        QStringList parts = relativeName.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        parts.removeLast();
        QTreeWidgetItem *parent = root;
        QString prefix;
        for (const QString &part : parts) {
            prefix += part + QLatin1Char('/');
            const QString id = rootId + QLatin1Char(':') + prefix;
            QTreeWidgetItem *folder = nullptr;
            for (int i = 0; i < parent->childCount() && !folder; ++i)
                if (parent->child(i)->data(0, IdRole).toString() == id)
                    folder = parent->child(i);
            if (!folder) {
                folder = child(parent, part, QString(), RefFolder);
                folder->setData(0, IdRole, id);
                folder->setData(0, HasEyeRole, true);
                folder->setExpanded(knownFolders.contains(id) ? expanded.contains(id) : false);
            }
            if (containsHead && !knownFolders.contains(id))
                folder->setExpanded(true);
            parent = folder;
        }
        return parent;
    };
    auto leafName = [](const QString &name) { return name.section(QLatin1Char('/'), -1); };

    QTreeWidgetItem *branches = group(QStringLiteral("branches"), tr("Ramas"), loc.branches.size());
    for (const auto &b : sortedRefs(loc.branches)) {
        QTreeWidgetItem *parent = placeInFolders(branches, QStringLiteral("branches"), b.name, b.isHead);
        QTreeWidgetItem *it = child(parent, leafName(b.name), b.target, RefBranch);
        it->setData(0, IdRole, b.name);
        withEye(it, QStringLiteral("heads:") + b.name);
        if (b.isHead) {
            QFont f = it->font(0);
            f.setBold(true);
            it->setFont(0, f);
            it->setText(0, QStringLiteral("● ") + leafName(b.name));
            it->setForeground(0, Theme::colors().accent);
        } else if (!b.hasRemote) {
            it->setForeground(0, Theme::colors().muted);
        }
        QString tip = b.name + QLatin1Char('\n');
        if (!b.hasRemote)
            tip += tr("Sin rama en el remoto") + QLatin1Char('\n');
        it->setToolTip(0, tip + tr("Doble clic para cambiar a esta rama"));
    }

    int remoteCount = 0;
    for (auto it = loc.remotes.cbegin(); it != loc.remotes.cend(); ++it)
        remoteCount += 1;
    QTreeWidgetItem *remotes = group(QStringLiteral("remotes"), tr("Remotos"), remoteCount);
    for (auto it = loc.remotes.cbegin(); it != loc.remotes.cend(); ++it) {
        QTreeWidgetItem *r = child(remotes, it.key(), QString(), RefOther);
        r->setExpanded(true);
        if (!it.value().isEmpty())
            r->setData(0, HasEyeRole, true);
        for (const auto &b : sortedRefs(it.value())) {
            const QString relative = b.name.mid(it.key().size() + 1);
            QTreeWidgetItem *parent = placeInFolders(r, QStringLiteral("remote:") + it.key(), relative, false);
            QTreeWidgetItem *rb = child(parent, leafName(relative), b.target, RefRemoteBranch);
            rb->setData(0, IdRole, b.name);
            rb->setData(0, RemoteRole, it.key());
            withEye(rb, QStringLiteral("remotes:") + b.name);
            rb->setToolTip(0, b.name + QLatin1Char('\n') + tr("Doble clic para trabajar en esta rama localmente"));
        }
    }

    QTreeWidgetItem *tags = group(QStringLiteral("tags"), tr("Etiquetas"), loc.tags.size());
    for (const auto &t : loc.tags)
        withEye(child(tags, t.name, t.target, RefTag), QStringLiteral("tags:") + t.name);

    QTreeWidgetItem *stashes = group(QStringLiteral("stashes"), tr("Stashes"), loc.stashes.size());
    for (const auto &s : loc.stashes) {
        QTreeWidgetItem *it = child(stashes, s.detail.isEmpty() ? s.name : s.detail, s.target, RefStash);
        it->setToolTip(0, s.name);
    }

    QTreeWidgetItem *subs = group(QStringLiteral("submodules"), tr("Submódulos"), loc.submodules.size());
    for (const QString &s : loc.submodules) {
        QTreeWidgetItem *it = child(subs, s, QDir::cleanPath(absolutePath(s)), RefSubmodule);
        it->setData(0, ChangesRole, -1);
        it->setData(0, BaseTipRole, tr("Doble clic para abrir el submódulo en una pestaña"));
        it->setToolTip(0, it->data(0, BaseTipRole).toString());
    }

    QTreeWidgetItem *wts = group(QStringLiteral("worktrees"), tr("Worktrees"), loc.worktrees.size());
    for (const auto &w : loc.worktrees) {
        QString label = QFileInfo(w.path).fileName();
        if (w.isMain)
            label = tr("%1 (principal)").arg(label.isEmpty() ? QDir(w.path).dirName() : label);
        if (w.locked)
            label += QStringLiteral(" \u{1F512}");
        if (!w.valid)
            label += QStringLiteral(" \u{26A0}");
        QTreeWidgetItem *it = child(wts, label, w.path, RefWorktree);
        it->setData(0, IdRole, w.name);
        QString tip = w.path;
        if (!w.branch.isEmpty())
            tip += QLatin1Char('\n') + w.branch;
        if (w.locked)
            tip += QLatin1Char('\n')
                + (w.lockReason.isEmpty() ? tr("Worktree bloqueado") : tr("Bloqueado: %1").arg(w.lockReason));
        if (!w.valid)
            tip += QLatin1Char('\n') + tr("El directorio de trabajo no es válido; «Reparar» o «Poda» puede ayudar.");
        if (w.prunable)
            tip += QLatin1Char('\n') + tr("Se puede podar (enlace huérfano en .git).");
        tip += QLatin1Char('\n') + tr("Doble clic para abrir en una pestaña Git");
        it->setData(0, BaseTipRole, tip);
        it->setToolTip(0, tip);
        it->setData(0, BadgeRole, w.branch);
        it->setData(0, ChangesRole, -1);
        if (w.isCurrent) {
            QFont f = it->font(0);
            f.setBold(true);
            it->setFont(0, f);
            it->setForeground(0, Theme::colors().accent);
        }
        if (!w.valid || w.prunable)
            it->setData(0, ChangesRole, QVariant());
    }

    // Olvida las referencias ocultas que ya no existen (ramas borradas, etiquetas quitadas…)
    QSet<QString> existing;
    for (QTreeWidgetItemIterator it(m_locations); *it; ++it) {
        const QString key = (*it)->data(0, VisKeyRole).toString();
        if (!key.isEmpty())
            existing.insert(key);
    }
    const qsizetype hiddenBefore = m_hiddenRefs.size();
    m_hiddenRefs.intersect(existing);
    if (m_hiddenRefs.size() != hiddenBefore)
        saveHiddenRefs();
    updateHiddenRoles();
    refreshLocationStates();
}

QStringList RepositoryView::visibilityKeys(const QTreeWidgetItem *item) const
{
    QStringList keys;
    const QString key = item->data(0, VisKeyRole).toString();
    if (!key.isEmpty())
        keys << key;
    for (int i = 0; i < item->childCount(); ++i)
        keys << visibilityKeys(item->child(i));
    return keys;
}

bool RepositoryView::isItemHidden(const QTreeWidgetItem *item) const
{
    const QStringList keys = visibilityKeys(item);
    return !keys.isEmpty() && std::all_of(keys.cbegin(), keys.cend(),
                                          [this](const QString &k) { return m_hiddenRefs.contains(k); });
}

void RepositoryView::updateHiddenRoles()
{
    for (QTreeWidgetItemIterator it(m_locations); *it; ++it)
        if ((*it)->data(0, HasEyeRole).toBool())
            (*it)->setData(0, HiddenRole, isItemHidden(*it));
}

void RepositoryView::toggleRefVisibility(QTreeWidgetItem *item)
{
    const QStringList keys = visibilityKeys(item);
    if (keys.isEmpty())
        return;
    if (isItemHidden(item)) {
        for (const QString &k : keys)
            m_hiddenRefs.remove(k);
    } else {
        for (const QString &k : keys)
            m_hiddenRefs.insert(k);
    }
    saveHiddenRefs();
    updateHiddenRoles();
    m_locations->viewport()->update();
    reloadCommits();
}

QString RepositoryView::hiddenRefsSettingsKey() const
{
    const QByteArray path = QDir::cleanPath(m_repo.workdir()).toUtf8();
    return QStringLiteral("git/hiddenRefs/")
           + QString::fromLatin1(QCryptographicHash::hash(path, QCryptographicHash::Md5).toHex());
}

void RepositoryView::loadHiddenRefs()
{
    const QStringList keys = QSettings().value(hiddenRefsSettingsKey()).toStringList();
    m_hiddenRefs = QSet<QString>(keys.cbegin(), keys.cend());
}

void RepositoryView::saveHiddenRefs() const
{
    QSettings settings;
    if (m_hiddenRefs.isEmpty()) {
        settings.remove(hiddenRefsSettingsKey());
        return;
    }
    QStringList keys(m_hiddenRefs.cbegin(), m_hiddenRefs.cend());
    keys.sort();
    settings.setValue(hiddenRefsSettingsKey(), keys);
}

void RepositoryView::refreshLocationStates()
{
    const int generation = ++*m_locationStateGeneration;
    QStringList paths;
    for (QTreeWidgetItemIterator it(m_locations); *it; ++it) {
        const int kind = (*it)->data(0, RefKindRole).toInt();
        if ((kind != RefSubmodule && kind != RefWorktree) || !(*it)->data(0, ChangesRole).isValid())
            continue;
        const QString path = (*it)->data(0, TargetRole).toString();
        if (const auto cached = m_locationStates.constFind(path); cached != m_locationStates.cend())
            applyLocationState(*it, *cached);
        paths << path;
    }

    const std::shared_ptr<std::atomic<int>> current = m_locationStateGeneration;
    const QPointer<RepositoryView> self(this);
    for (const QString &path : std::as_const(paths)) {
        QThreadPool::globalInstance()->start([current, generation, self, path] {
            if (*current != generation)
                return;
            const GitRepository::WorkState state = GitRepository::workState(path);
            if (*current != generation)
                return;
            QMetaObject::invokeMethod(QCoreApplication::instance(), [current, generation, self, path, state] {
                if (!self || *current != generation)
                    return;
                self->m_locationStates.insert(path, state);
                for (QTreeWidgetItemIterator it(self->m_locations); *it; ++it) {
                    const int kind = (*it)->data(0, RefKindRole).toInt();
                    if ((kind == RefSubmodule || kind == RefWorktree)
                        && (*it)->data(0, TargetRole).toString() == path)
                        self->applyLocationState(*it, state);
                }
            }, Qt::QueuedConnection);
        });
    }
}

void RepositoryView::applyLocationState(QTreeWidgetItem *item, const GitRepository::WorkState &state)
{
    const bool submodule = item->data(0, RefKindRole).toInt() == RefSubmodule;
    const QString baseTip = item->data(0, BaseTipRole).toString();
    if (!state.initialized) {
        if (submodule) {
            item->setData(0, BadgeRole, tr("sin inicializar"));
            item->setData(0, BadgeMutedRole, true);
            item->setToolTip(0, tr("Submódulo sin inicializar") + QLatin1Char('\n') + baseTip);
        }
        item->setData(0, ChangesRole, 0);
        return;
    }
    item->setData(0, BadgeMutedRole, false);
    item->setData(0, BadgeRole, state.branch.isEmpty() ? state.shortId : state.branch);
    item->setData(0, ChangesRole, state.changes);
    QStringList lines;
    if (submodule)
        lines << (state.branch.isEmpty() ? tr("HEAD desacoplado en %1").arg(state.shortId)
                                         : tr("Rama: %1").arg(state.branch));
    lines << (state.changes == 0 ? tr("Sin cambios locales") : tr("Archivos con cambios: %1").arg(state.changes));
    lines << baseTip;
    item->setToolTip(0, lines.join(QLatin1Char('\n')));
}

void RepositoryView::reloadCommits(bool refreshDetail)
{
    BATCODE_PROFILE("vista.historial");
    const bool wasWorking = m_workingSelected;
    const QString selected = m_selectedCommit;

    const QSignalBlocker blocker(m_commits);
    m_commits->clear();

    // Elemento "cambios actuales"
    int untracked = 0;
    for (const auto &f : m_unstagedChanges)
        if (f.code == QLatin1Char('?'))
            ++untracked;
    const int unstaged = int(m_unstagedChanges.size()) - untracked;
    QStringList parts;
    if (!m_stagedChanges.isEmpty())
        parts << tr("%1 preparado(s)").arg(m_stagedChanges.size());
    if (unstaged > 0)
        parts << tr("%1 sin preparar").arg(unstaged);
    if (untracked > 0)
        parts << tr("%1 sin seguimiento").arg(untracked);

    auto *working = new QListWidgetItem(m_commits);
    working->setData(KindRole, 0);
    working->setData(SummaryRole, parts.isEmpty() ? tr("Sin cambios") : parts.join(QStringLiteral(", ")));
    working->setData(AuthorRole, parts.isEmpty() ? tr("Directorio de trabajo limpio") : tr("Confirmar cambios"));

    // Historial (todas las ramas)
    QHash<QString, QStringList> labels = m_repo.refLabels();
    if (!m_hiddenRefs.isEmpty()) {
        QSet<QString> hiddenLabels;
        for (const QString &key : std::as_const(m_hiddenRefs)) {
            const QString name = key.section(QLatin1Char(':'), 1);
            hiddenLabels.insert(key.startsWith(QLatin1String("tags:")) ? QStringLiteral("tag:") + name : name);
        }
        for (QStringList &l : labels)
            l.removeIf([&](const QString &label) { return hiddenLabels.contains(label); });
    }
    const QString head = m_repo.headCommitId();
    QListWidgetItem *toSelect = wasWorking ? working : nullptr;
    const QList<GitRepository::CommitInfo> history = m_repo.log(m_commitLimit, true, m_hiddenRefs);
    m_historyComplete = history.size() < m_commitLimit;

    // Grafo: los cambios actuales son una fila más cuyo padre es HEAD (línea discontinua)
    QList<CommitGraph::Input> graphInput;
    graphInput.reserve(history.size() + 1);
    graphInput.append({QStringLiteral("<working>"), head.isEmpty() ? QStringList() : QStringList{head}, true});
    for (const auto &ci : history)
        graphInput.append({ci.id, ci.parents, false});
    const QList<CommitGraph::Row> graph = CommitGraph::layout(graphInput);
    working->setData(GraphRole, QVariant::fromValue(graph.first()));

    for (int i = 0; i < history.size(); ++i) {
        const GitRepository::CommitInfo &ci = history.at(i);
        auto *item = new QListWidgetItem(m_commits);
        item->setData(GraphRole, QVariant::fromValue(graph.at(i + 1)));
        item->setData(KindRole, 1);
        item->setData(IdRole, ci.id);
        item->setData(SummaryRole, ci.summary);
        item->setData(AuthorRole, ci.author);
        item->setData(DateRole, formatDate(ci.time));
        item->setData(LabelsRole, labels.value(ci.id));
        item->setData(MergeRole, ci.parentCount > 1);
        item->setData(HeadRole, ci.id == head);
        item->setToolTip(QStringLiteral("%1\n%2").arg(ci.id, ci.summary));
        if (!wasWorking && ci.id == selected)
            toSelect = item;
    }

    if (!toSelect)
        toSelect = working;
    m_commits->setCurrentItem(toSelect);
    m_workingSelected = toSelect == working;
    m_selectedCommit = toSelect->data(IdRole).toString();
    if (refreshDetail)
        showSelection();
}

void RepositoryView::showSelection()
{
    if (m_workingSelected)
        showWorkingDirectory();
    else
        showCommit(m_selectedCommit);
}

// Sitio de un archivo en el detalle. Con miles de archivos cambiados, crear todos los
// FileDiffWidget bloquea la interfaz: el hueco ocupa la altura de la cabecera plegada
// y crea el widget cuando se acerca a la zona visible.
class LazyFileSlot : public QWidget
{
public:
    using Builder = std::function<FileDiffWidget *(QWidget *parent)>;

    // placeholderHeight <= 0: sin altura fija (se materializa enseguida)
    LazyFileSlot(Builder build, int placeholderHeight, QWidget *parent)
        : QWidget(parent), m_build(std::move(build))
    {
        if (placeholderHeight > 0)
            setFixedHeight(placeholderHeight);
    }

    bool isMaterialized() const { return m_widget; }

    // Saca el diff ya creado para reutilizarlo en la siguiente vista (queda sin padre, oculto)
    FileDiffWidget *takeWidget()
    {
        FileDiffWidget *w = m_widget;
        m_widget = nullptr;
        if (w)
            w->setParent(nullptr);
        return w;
    }

    FileDiffWidget *materialize()
    {
        if (!m_widget && m_build) {
            const Builder build = std::move(m_build);
            m_build = nullptr;
            m_widget = build(this);
            auto *l = new QVBoxLayout(this);
            l->setContentsMargins(0, 0, 0, 0);
            l->addWidget(m_widget);
            setMinimumHeight(0);
            setMaximumHeight(QWIDGETSIZE_MAX);
            if (isVisible())
                m_widget->show();
        }
        return m_widget;
    }

private:
    Builder m_build;
    FileDiffWidget *m_widget = nullptr;
};

namespace {
// Secciones (o commits) con más archivos: diffs plegados y creados al verse
constexpr int kLazyFileThreshold = 40;
}

void RepositoryView::queueMaterializeSlots()
{
    if (m_materializeQueued || m_lazySlots.isEmpty())
        return;
    m_materializeQueued = true;
    QTimer::singleShot(0, this, &RepositoryView::materializeVisibleSlots);
}

void RepositoryView::materializeVisibleSlots()
{
    m_materializeQueued = false;
    QWidget *content = m_detail->widget();
    if (!content || m_lazySlots.isEmpty())
        return;
    if (content->layout())
        content->layout()->activate();
    const int top = m_detail->verticalScrollBar()->value();
    const int height = m_detail->viewport()->height();
    // Una pantalla de margen por arriba y por abajo
    const int from = top - height;
    const int to = top + 2 * height;
    for (auto it = m_lazySlots.begin(); it != m_lazySlots.end();) {
        LazyFileSlot *slot = *it;
        if (!slot || slot->isMaterialized()) {
            it = m_lazySlots.erase(it);
            continue;
        }
        if (slot->y() + slot->height() >= from && slot->y() <= to) {
            slot->materialize();
            it = m_lazySlots.erase(it);
        } else {
            ++it;
        }
    }
}

void RepositoryView::setDetailWidget(QWidget *content, QWidget *header)
{
    m_fileSlots.clear();
    m_lazySlots.clear();
    if (m_detailHeader) {
        m_detailHeader->hide();
        m_detailHeader->deleteLater();
        m_detailHeader = nullptr;
    }
    if (header) {
        static_cast<QVBoxLayout *>(m_detailPane->layout())->insertWidget(0, header);
        m_detailHeader = header;
    }
    // El contenido anterior se borra después: puede que estemos dentro de una
    // señal de uno de sus botones (Preparar, Quitar, Commit...)
    if (QWidget *old = m_detail->takeWidget()) {
        old->hide();
        old->deleteLater();
    }
    m_detail->setWidget(content);
}

void RepositoryView::scrollToFile(const QString &key)
{
    LazyFileSlot *slot = m_fileSlots.value(key);
    if (!slot)
        return;
    FileDiffWidget *w = slot->materialize();
    if (!w)
        return;
    w->setExpanded(true);
    QTimer::singleShot(0, this, [this, slot = QPointer<LazyFileSlot>(slot)] {
        if (slot)
            m_detail->verticalScrollBar()->setValue(slot->y());
    });
}

// ---------------------------------------------------------------------------
// Detalle: cambios actuales (formulario de commit)
// ---------------------------------------------------------------------------
void RepositoryView::showWorkingDirectory()
{
    BATCODE_PROFILE("vista.mostrar_cambios");
    const Theme::Colors &c = Theme::colors();
    const int scroll = m_detail->verticalScrollBar()->value();

    // Los diffs de archivos que no cambiaron se reutilizan: no se vuelven a crear ni a resaltar,
    // y conservan si estaban plegados y lo que mostraban sus visores (un vídeo sigue sonando)
    for (auto it = m_fileSlots.cbegin(); it != m_fileSlots.cend(); ++it) {
        LazyFileSlot *slot = it.value();
        if (!slot || !slot->isMaterialized())
            continue;
        if (FileDiffWidget *w = slot->takeWidget()) {
            const QString reuseKey = w->property("batcodeReuseKey").toString();
            if (reuseKey.isEmpty() || m_reusableDiffs.contains(reuseKey))
                w->deleteLater();
            else
                m_reusableDiffs.insert(reuseKey, w);
        }
    }

    auto *content = new QWidget;
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    const QList<GitRepository::FileChange> staged = m_stagedChanges;
    const QList<GitRepository::FileChange> unstagedAll = m_unstagedChanges;
    QList<GitRepository::FileChange> unstaged, untracked;
    for (const auto &f : unstagedAll)
        (f.code == QLatin1Char('?') ? untracked : unstaged) << f;

    // --- Formulario de commit (fijo arriba: no se desplaza con la lista) ---
    auto *form = new QWidget;
    form->setAutoFillBackground(true);
    {
        QPalette fp = form->palette();
        fp.setColor(QPalette::Window, c.background);
        form->setPalette(fp);
    }
    auto *fl = new QVBoxLayout(form);
    fl->setContentsMargins(12, 12, 12, 0);
    auto *message = new QPlainTextEdit(form);
    message->setObjectName(QStringLiteral("commitMessage"));
    message->setPlaceholderText(tr("Mensaje del commit"));
    message->setFont(Theme::editorFont());
    message->setFixedHeight(96);
    message->setTabChangesFocus(true);
    message->setPlainText(m_commitDraft);
    connect(message, &QPlainTextEdit::textChanged, this, [this, message] { m_commitDraft = message->toPlainText(); });
    message->installEventFilter(this);
    message->setProperty("batcodeCommitBox", true);

    const QString sig = m_repo.signatureText();
    auto *who = mutedLabel(sig.isEmpty() ? tr("Configura user.name y user.email en Git") : sig, form);
    auto *commitBtn = new QPushButton(staged.isEmpty() ? tr("Nada que confirmar")
                                                       : (staged.size() == 1 ? tr("Commit 1 archivo")
                                                                             : tr("Commit %1 archivos").arg(staged.size())),
                                      form);
    commitBtn->setObjectName(QStringLiteral("primary"));
    commitBtn->setEnabled(!staged.isEmpty());
    commitBtn->setMinimumWidth(220);
    commitBtn->setToolTip(tr("Ctrl+Enter en el mensaje"));
    connect(commitBtn, &QPushButton::clicked, this, &RepositoryView::doCommit);

    auto *row = new QHBoxLayout;
    row->addWidget(who, 1);
    row->addWidget(commitBtn);
    fl->addWidget(message);
    fl->addLayout(row);
    auto *formLine = new QFrame(form);   // separación con la lista de archivos
    formLine->setFrameShape(QFrame::HLine);
    formLine->setFixedHeight(1);
    formLine->setStyleSheet(QStringLiteral("background:%1; border:none;").arg(c.border.name()));
    fl->addWidget(formLine);

    // --- Lista de archivos (pestaña "Archivos") ---
    // Se conserva la selección por ruta (un archivo preparado sigue seleccionado en su nueva sección)
    QSet<QString> previouslySelected;
    if (m_filesAreWorking)
        for (const FileRef &f : selectedFiles())
            previouslySelected.insert(f.path);
    m_files->clear();
    m_filesAreWorking = true;
    m_sectionFiles.clear();
    auto addFileHeader = [this](const QString &id, const QString &text, int count) {
        const bool collapsed = m_collapsedSections.contains(id);
        auto *h = new QListWidgetItem(QStringLiteral("%1  %2 (%3)")
                                          .arg(collapsed ? QChar(0x25B6) : QChar(0x25BC))
                                          .arg(text.toUpper())
                                          .arg(count),
                                      m_files);
        h->setFlags(Qt::ItemIsEnabled);   // no seleccionable: clic = plegar/desplegar
        h->setData(SectionHeaderRole, id);
        QFont f = h->font();
        f.setBold(true);
        h->setFont(f);
        h->setForeground(Theme::colors().muted);
    };

    QHash<QString, QPointer<LazyFileSlot>> fileSlots;
    QList<QPointer<LazyFileSlot>> lazySlots;
    int placeholderHeight = -1;   // altura de una cabecera de archivo plegada
    auto addFileSlot = [&](const QString &key, const LazyFileSlot::Builder &build, bool lazy) {
        auto *slot = new LazyFileSlot(build, lazy ? placeholderHeight : 0, content);
        if (!lazy || placeholderHeight <= 0) {
            slot->materialize();
            if (lazy) {
                slot->ensurePolished();
                placeholderHeight = slot->sizeHint().height();
            }
        } else {
            lazySlots.append(slot);
        }
        layout->addWidget(slot);
        fileSlots.insert(key, slot);
    };
    auto addSection = [&](const QString &id, const QString &title, const QList<GitRepository::FileChange> &files,
                          const QString &bulkText, std::function<bool()> bulkAction) {
        if (files.isEmpty())
            return;
        QList<FileRef> &refs = m_sectionFiles[id];
        for (const auto &f : files)
            refs.append({f.path, id, f.code});
        const bool collapsed = m_collapsedSections.contains(id);
        auto *header = new SectionHeader(title, int(files.size()), collapsed, content);
        header->onToggle = [this, id] { toggleSection(id); };
        header->onMenu = [this, id](const QPoint &pos) { showSectionMenu(id, pos); };
        layout->addWidget(header);
        auto *bulk = new QToolButton(header);
        bulk->setText(bulkText);
        header->layout->addWidget(bulk);
        connect(bulk, &QToolButton::clicked, this, [this, bulkAction, bulkText] {
            report(bulkAction(), bulkText.toLower());
            reload();
        });
        addFileHeader(id, title, int(files.size()));
        if (collapsed)
            return;   // plegada: ni diffs ni archivos en la lista

        const auto hunkActionsFor = [](const QString &section) {
            if (section == QLatin1String("unstaged"))
                return FileDiffWidget::HunkActions::Unstaged;
            if (section == QLatin1String("staged"))
                return FileDiffWidget::HunkActions::Staged;
            return FileDiffWidget::HunkActions::None;
        };
        const FileDiffWidget::HunkActions hunkActions = hunkActionsFor(id);
        const bool lazy = files.size() > kLazyFileThreshold;
        for (const auto &f : files) {
            const QString key = id + QLatin1Char(':') + f.path;
            auto build = [this, f, id, key, lazy, hunkActions](QWidget *parent) {
                const QString reuseKey = lazy ? QString()
                                              : QStringLiteral("%1|%2|%3|%4|%5|%6|%7")
                                                    .arg(key, QString(f.code), f.oldPath)
                                                    .arg(qHash(f.patch))
                                                    .arg(f.additions)
                                                    .arg(f.deletions)
                                                    .arg(int(f.binary) * 2 + int(f.truncated));
                if (!reuseKey.isEmpty()) {
                    if (QPointer<FileDiffWidget> old = m_reusableDiffs.take(reuseKey)) {
                        old->setParent(parent);
                        return old.data();
                    }
                }
                auto *w = new FileDiffWidget(f, parent, hunkActions);
                w->setProperty("batcodeReuseKey", reuseKey);
                // Binarios con visor: preparados = HEAD → índice; el resto = índice → disco
                if (id == QLatin1String("staged"))
                    w->setVersions(m_repo.workdir(), QStringLiteral("HEAD"), QStringLiteral(""));
                else
                    w->setVersions(m_repo.workdir(), QStringLiteral(""), FileDiffWidget::kWorkTree);
                if (lazy)
                    w->setExpanded(false);
                const QString abs = QDir(m_repo.workdir()).absoluteFilePath(f.path);
                if (id == QLatin1String("staged")) {
                    connect(w->addAction(tr("Quitar"), tr("Quitar de preparados")), &QToolButton::clicked, this,
                            [this, f] { report(m_repo.unstage(f.path), tr("quitar de preparados")); reload(); });
                } else {
                    connect(w->addAction(tr("Preparar"), tr("Añadir al próximo commit")), &QToolButton::clicked, this,
                            [this, f] { report(m_repo.stage(f.path), tr("preparar")); reload(); });
                    if (id == QLatin1String("unstaged")) {
                        connect(w->addAction(tr("Descartar"), tr("Descartar los cambios de este archivo")),
                                &QToolButton::clicked, this, [this, f] {
                                    const auto answer = QMessageBox::warning(
                                        this, tr("Descartar cambios"),
                                        tr("¿Descartar los cambios sin preparar de\n%1?\n\nEsta acción no se puede deshacer.")
                                            .arg(f.path),
                                        QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
                                    if (answer != QMessageBox::Discard)
                                        return;
                                    report(m_repo.discard(f.path), tr("descartar"));
                                    reload();
                                });
                    }
                }
                if (f.code != QLatin1Char('D')) {
                    connect(w->addAction(tr("Abrir"), tr("Abrir en el editor")), &QToolButton::clicked, this,
                            [this, abs] { Q_EMIT openFileRequested(abs); });
                }
                connect(w, &FileDiffWidget::contextMenuRequested, this, [this, key](const QPoint &pos) {
                    selectFileForMenu(key);
                    showFileMenu(pos);
                });
                if (id == QLatin1String("unstaged")) {
                    connect(w, &FileDiffWidget::hunkStageRequested, this,
                            [this, f](int index) { stageHunk(f, index); });
                    connect(w, &FileDiffWidget::hunkDiscardRequested, this,
                            [this, f](int index) { discardUnstagedHunk(f, index); });
                } else if (id == QLatin1String("staged")) {
                    connect(w, &FileDiffWidget::hunkUnstageRequested, this,
                            [this, f](int index) { unstageHunk(f, index); });
                    connect(w, &FileDiffWidget::hunkDiscardRequested, this,
                            [this, f](int index) { discardStagedHunk(f, index); });
                }
                return w;
            };
            addFileSlot(key, build, lazy);

            auto *fi = new QListWidgetItem(QStringLiteral("%1   %2").arg(f.code == QLatin1Char('?') ? QLatin1Char('U') : f.code).arg(f.path), m_files);
            fi->setForeground(colorForChangeCode(f.code));
            fi->setData(KeyRole, key);
            fi->setData(FilePathRole, f.path);
            fi->setData(SectionRole, id);
            fi->setData(CodeRole, QString(f.code));
            fi->setToolTip(describeChangeCode(f.code));
            if (previouslySelected.contains(f.path))
                fi->setSelected(true);
        }
    };
    // Mismo orden que Sublime Merge: modificados, sin seguimiento y preparados
    const auto pathsOf = [](const QList<GitRepository::FileChange> &files) {
        QStringList paths;
        paths.reserve(files.size());
        for (const auto &f : files)
            paths << f.path;
        return paths;
    };
    addSection(QStringLiteral("unstaged"), tr("Archivos modificados"), unstaged, tr("Preparar todo"),
               [this, paths = pathsOf(unstaged)] { return m_repo.stagePaths(paths); });
    addSection(QStringLiteral("untracked"), tr("Archivos sin seguimiento"), untracked, tr("Preparar todo"),
               [this, paths = pathsOf(untracked)] { return m_repo.stagePaths(paths); });
    addSection(QStringLiteral("staged"), tr("Archivos preparados"), staged, tr("Quitar todo"), [this] { return m_repo.unstageAll(); });

    if (staged.isEmpty() && unstagedAll.isEmpty()) {
        auto *clean = mutedLabel(tr("No hay cambios en el directorio de trabajo."), content);
        clean->setAlignment(Qt::AlignCenter);
        clean->setContentsMargins(0, 40, 0, 0);
        layout->addWidget(clean);
    }
    layout->addStretch(1);
    groupFileList();

    setDetailWidget(content, form);
    m_fileSlots = fileSlots;
    m_lazySlots = lazySlots;
    queueMaterializeSlots();
    QTimer::singleShot(0, this, [this, scroll] {
        m_detail->verticalScrollBar()->setValue(scroll);
        // Los que no se reutilizaron (el archivo cambió o ya no está) se borran
        for (const QPointer<FileDiffWidget> &w : std::as_const(m_reusableDiffs))
            if (w)
                w->deleteLater();
        m_reusableDiffs.clear();
    });
}

void RepositoryView::doCommit()
{
    BATCODE_PROFILE("vista.hacer_commit");
    QString id;
    const bool ok = m_repo.commit(m_commitDraft, &id);
    report(ok, tr("hacer commit"));
    if (!ok)
        return;
    appendLog(QStringLiteral("commit %1: %2\n").arg(id.left(7), m_commitDraft.trimmed().section(QLatin1Char('\n'), 0, 0)));
    m_commitDraft.clear();
    Q_EMIT statusMessage(tr("Commit %1 creado").arg(id.left(7)));
    reload();
}

// ---------------------------------------------------------------------------
// Detalle: un commit
// ---------------------------------------------------------------------------
void RepositoryView::showCommit(const QString &commitId)
{
    BATCODE_PROFILE("vista.mostrar_commit", commitId.left(10));
    const Theme::Colors &c = Theme::colors();
    const GitRepository::CommitDetails d = m_repo.commitDetails(commitId);
    const QList<GitRepository::FileChange> changes = m_repo.commitChanges(commitId);

    auto *content = new QWidget;
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // --- Cabecera ---
    auto *headerBox = new QWidget(content);
    auto *hl = new QVBoxLayout(headerBox);
    hl->setContentsMargins(16, 14, 16, 14);
    hl->setSpacing(8);

    auto *summary = new QLabel(d.summary, headerBox);
    QFont sf = summary->font();
    sf.setPointSizeF(sf.pointSizeF() * 1.35);
    sf.setBold(true);
    summary->setFont(sf);
    summary->setWordWrap(true);
    summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    hl->addWidget(summary);

    if (!d.body.isEmpty()) {
        auto *body = new QLabel(d.body, headerBox);
        body->setWordWrap(true);
        body->setFont(Theme::editorFont());
        body->setTextInteractionFlags(Qt::TextSelectableByMouse);
        hl->addWidget(body);
    }

    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(16);
    grid->setVerticalSpacing(4);
    int row = 0;
    auto addRow = [&](const QString &name, QWidget *value) {
        grid->addWidget(mutedLabel(name, headerBox), row, 0, Qt::AlignTop);
        grid->addWidget(value, row, 1);
        ++row;
    };
    auto selectable = [&](const QString &text) {
        auto *l = new QLabel(text, headerBox);
        l->setTextInteractionFlags(Qt::TextSelectableByMouse);
        return l;
    };
    addRow(tr("Autor"), selectable(QStringLiteral("%1 <%2>").arg(d.authorName, d.authorEmail)));
    addRow(tr("Fecha"), selectable(formatDate(d.authorTime)));
    if (d.committerName != d.authorName)
        addRow(tr("Confirmado por"), selectable(QStringLiteral("%1, %2").arg(d.committerName, formatDate(d.commitTime))));
    auto *sha = new CopyOnClickLabel(d.id, headerBox);
    sha->setFont(Theme::editorFont());
    addRow(tr("Commit"), sha);
    grid->setAlignment(sha, Qt::AlignLeft);
    if (!d.parents.isEmpty()) {
        QStringList links;
        for (const QString &p : d.parents)
            links << QStringLiteral("<a href='%1' style='color:%2'>%3</a>").arg(p, c.function.name(), p.left(10));
        auto *parents = new QLabel(links.join(QStringLiteral(", ")), headerBox);
        parents->setTextFormat(Qt::RichText);
        parents->setFont(Theme::editorFont());
        connect(parents, &QLabel::linkActivated, this, &RepositoryView::selectCommit);
        addRow(d.parents.size() > 1 ? tr("Padres") : tr("Padre"), parents);
    }
    grid->setColumnStretch(1, 1);
    hl->addLayout(grid);
    layout->addWidget(headerBox);

    // --- Archivos ---
    int adds = 0, dels = 0;
    for (const auto &f : changes) {
        adds += f.additions;
        dels += f.deletions;
    }
    QHBoxLayout *actions = nullptr;
    layout->addWidget(sectionTitle(changes.size() == 1 ? tr("1 archivo cambiado") : tr("%1 archivos cambiados").arg(changes.size()),
                                   -1, content, &actions));
    auto *totals = new QLabel(QStringLiteral("<span style='color:%1'>+%2</span>&nbsp;&nbsp;<span style='color:%3'>−%4</span>")
                                  .arg(c.added.name()).arg(adds).arg(c.removed.name()).arg(dels),
                              content);
    actions->addWidget(totals);

    m_files->clear();
    m_filesAreWorking = false;
    QHash<QString, QPointer<LazyFileSlot>> fileSlots;
    QList<QPointer<LazyFileSlot>> lazySlots;
    int placeholderHeight = -1;
    const bool many = changes.size() > kLazyFileThreshold;
    const QString parentId = d.parents.isEmpty() ? QString() : d.parents.first();   // con merges, el primero
    const QString thisId = d.id;
    for (const auto &f : changes) {
        const QString key = QStringLiteral("commit:") + f.path;
        auto build = [this, f, key, many, parentId, thisId](QWidget *parent) {
            auto *w = new FileDiffWidget(f, parent);
            w->setVersions(m_repo.workdir(), parentId, thisId);
            if (many)
                w->setExpanded(false);
            if (f.code != QLatin1Char('D')) {
                const QString abs = QDir(m_repo.workdir()).absoluteFilePath(f.path);
                connect(w->addAction(tr("Abrir"), tr("Abrir la versión actual en el editor")), &QToolButton::clicked,
                        this, [this, abs] { Q_EMIT openFileRequested(abs); });
            }
            connect(w, &FileDiffWidget::contextMenuRequested, this, [this, key](const QPoint &pos) {
                selectFileForMenu(key);
                showFileMenu(pos);
            });
            return w;
        };
        auto *slot = new LazyFileSlot(build, many ? placeholderHeight : 0, content);
        if (!many || placeholderHeight <= 0) {
            slot->materialize();
            if (many) {
                slot->ensurePolished();
                placeholderHeight = slot->sizeHint().height();
            }
        } else {
            lazySlots.append(slot);
        }
        layout->addWidget(slot);
        fileSlots.insert(key, slot);

        auto *fi = new QListWidgetItem(QStringLiteral("%1   %2").arg(f.code).arg(f.path), m_files);
        fi->setForeground(colorForChangeCode(f.code));
        fi->setData(KeyRole, key);
        fi->setData(FilePathRole, f.path);
        fi->setData(SectionRole, QStringLiteral("commit"));
        fi->setData(CodeRole, QString(f.code));
        fi->setToolTip(QStringLiteral("%1  (+%2 −%3)").arg(describeChangeCode(f.code)).arg(f.additions).arg(f.deletions));
    }
    layout->addStretch(1);
    groupFileList();

    setDetailWidget(content);
    m_fileSlots = fileSlots;
    m_lazySlots = lazySlots;
    queueMaterializeSlots();
    m_detail->verticalScrollBar()->setValue(0);
}

void RepositoryView::selectCommit(const QString &commitId)
{
    for (int i = 0; i < m_commits->count(); ++i) {
        QListWidgetItem *item = m_commits->item(i);
        if (item->data(IdRole).toString() == commitId) {
            m_middleTabs->setCurrentWidget(m_commits);
            m_commits->setCurrentItem(item);
            m_commits->scrollToItem(item, QAbstractItemView::PositionAtCenter);
            return;
        }
    }
    // Fuera del historial cargado (p. ej. un stash): se muestra igualmente
    const QSignalBlocker blocker(m_commits);
    m_commits->clearSelection();
    m_commits->setCurrentItem(nullptr);
    m_workingSelected = false;
    m_selectedCommit = commitId;
    showCommit(commitId);
}

// ---------------------------------------------------------------------------
// Ubicaciones
// ---------------------------------------------------------------------------
void RepositoryView::onLocationClicked(QTreeWidgetItem *item)
{
    if (!item || !item->parent())
        return;
    const int kind = item->data(0, RefKindRole).toInt();
    if (kind == RefSubmodule || kind == RefWorktree)   // TargetRole es una carpeta, no un commit
        return;
    const QString target = item->data(0, TargetRole).toString();
    if (!target.isEmpty())
        selectCommit(target);
}

void RepositoryView::onLocationDoubleClicked(QTreeWidgetItem *item)
{
    if (!item)
        return;
    const int kind = item->data(0, RefKindRole).toInt();
    if (kind == RefBranch)
        checkout(item->data(0, IdRole).toString());
    else if (kind == RefRemoteBranch)
        checkoutRemoteBranch(item->data(0, IdRole).toString(), item->data(0, RemoteRole).toString());
    else if (kind == RefSubmodule)
        openSubmodule(item->data(0, IdRole).toString());
    else if (kind == RefWorktree)
        openWorktreePath(item->data(0, TargetRole).toString());
}

// "origin/feature/x": si ya hay una rama local "feature/x" se cambia a ella; si no, se crea
// enlazada a la remota (git switch --track) y se cambia a ella.
void RepositoryView::checkoutRemoteBranch(const QString &remoteBranch, const QString &remote)
{
    const QString local = remoteBranch.mid(remote.size() + 1);
    if (local.isEmpty())
        return;
    for (const auto &b : m_repo.locations().branches)
        if (b.name == local) {
            checkout(local);
            return;
        }
    const auto mode = askSubmoduleSwitch(
        local, tr("¿Crear la rama local «%1» desde «%2» y cambiar a ella?").arg(local, remoteBranch), true);
    if (!mode)
        return;
    m_workingSelected = true;
    switchBranchWithGit({QStringLiteral("switch"), QStringLiteral("--track"), remoteBranch},
                        QStringLiteral("git switch --track ") + remoteBranch, local, *mode);
}

namespace {

#ifndef Q_OS_WIN
QString terminalExecutable()
{
    const QString preferred = qEnvironmentVariable("TERMINAL");
    if (!preferred.isEmpty() && !QStandardPaths::findExecutable(preferred).isEmpty())
        return preferred;
    for (const char *t : {"x-terminal-emulator", "gnome-terminal", "konsole", "xfce4-terminal", "kitty",
                          "alacritty", "wezterm", "tilix", "xterm"}) {
        if (!QStandardPaths::findExecutable(QLatin1String(t)).isEmpty())
            return QLatin1String(t);
    }
    return QString();
}
#endif

} // namespace

GitRepository::Locations::WorktreeInfo RepositoryView::worktreeFromItem(QTreeWidgetItem *item) const
{
    const QString path = QDir::cleanPath(item->data(0, TargetRole).toString());
    for (const auto &w : m_repo.locations().worktrees)
        if (QDir::cleanPath(w.path) == path)
            return w;
    return {};
}

void RepositoryView::openWorktreePath(const QString &path)
{
    const QString abs = QDir::cleanPath(path);
    if (abs == QDir::cleanPath(m_repo.workdir()))
        Q_EMIT statusMessage(tr("Ya estás en este worktree"));
    else
        Q_EMIT openRepositoryRequested(abs);
}

void RepositoryView::openWorktreeTerminal(const QString &path)
{
    const QString dir = QDir::cleanPath(path);
#ifndef Q_OS_WIN
    const QString terminal = terminalExecutable();
    if (!terminal.isEmpty()) {
        if (QProcess::startDetached(terminal, {}, dir))
            return;
    }
    QMessageBox::warning(this, tr("Abrir terminal"), tr("No se encontró ninguna terminal para abrir en «%1».").arg(dir));
#else
    QProcess::startDetached(QStringLiteral("cmd.exe"), {QStringLiteral("/k"), QStringLiteral("cd /d"), dir}, dir);
#endif
}

void RepositoryView::showWorktreeGroupMenu(const QPoint &pos)
{
    QMenu menu(this);
    QAction *add = menu.addAction(tr("Añadir worktree…"), this, &RepositoryView::addWorktree);
    add->setEnabled(!isBusy());
    QAction *prune = menu.addAction(tr("Podar worktrees huérfanos…"), this, &RepositoryView::pruneWorktrees);
    prune->setEnabled(!isBusy());
    QAction *repair = menu.addAction(tr("Reparar todos los worktrees"), this, [this] {
        runGit({QStringLiteral("worktree"), QStringLiteral("repair")}, QStringLiteral("git worktree repair"));
    });
    repair->setEnabled(!isBusy());
    menu.exec(m_locations->viewport()->mapToGlobal(pos));
}

void RepositoryView::addWorktree()
{
    const GitRepository::Locations loc = m_repo.locations();
    QStringList branches;
    for (const auto &b : loc.branches)
        branches << b.name;
    if (branches.isEmpty()) {
        QMessageBox::information(this, tr("Añadir worktree"), tr("No hay ramas locales para enlazar."));
        return;
    }
    bool ok = false;
    const QString branch = QInputDialog::getItem(this, tr("Añadir worktree"), tr("Rama a comprobar:"), branches, 0,
                                                 false, &ok);
    if (!ok || branch.isEmpty())
        return;
    const QString suggested =
        QDir(m_repo.workdir()).filePath(QStringLiteral("../") + QFileInfo(m_repo.workdir()).fileName() + QLatin1Char('-')
                                     + branch.section(QLatin1Char('/'), -1));
    const QString path = QInputDialog::getText(this, tr("Añadir worktree"),
                                               tr("Carpeta del nuevo worktree:\n(rama «%1»)").arg(branch),
                                               QLineEdit::Normal, QDir::cleanPath(suggested), &ok)
                             .trimmed();
    if (!ok || path.isEmpty())
        return;
    runGit({QStringLiteral("worktree"), QStringLiteral("add"), QDir::cleanPath(path), branch},
           QStringLiteral("git worktree add ") + path + QLatin1Char(' ') + branch);
}

void RepositoryView::removeWorktree(const GitRepository::Locations::WorktreeInfo &wt, bool force)
{
    if (wt.isMain) {
        QMessageBox::information(this, tr("Worktree"), tr("No se puede eliminar el worktree principal."));
        return;
    }
    QString question =
        force ? tr("¿Eliminar el worktree en «%1» a la fuerza (puede perder cambios sin guardar)?").arg(wt.path)
              : tr("¿Eliminar el worktree en «%1»?").arg(wt.path);
    if (wt.locked)
        question += QLatin1Char('\n') + tr("Está bloqueado; quizá necesites «Eliminar a la fuerza».");
    const auto answer =
        QMessageBox::warning(this, tr("Eliminar worktree"), question,
                             force ? QMessageBox::Yes | QMessageBox::Cancel : QMessageBox::Yes | QMessageBox::Cancel,
                             QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;
    QStringList args{QStringLiteral("worktree"), QStringLiteral("remove")};
    if (force)
        args << QStringLiteral("--force");
    args << wt.path;
    runGit(args, QStringLiteral("git worktree remove") + (force ? QStringLiteral(" --force ") : QStringLiteral(" "))
             + wt.path);
}

void RepositoryView::lockWorktree(const GitRepository::Locations::WorktreeInfo &wt)
{
    bool ok = false;
    const QString reason = QInputDialog::getText(this, tr("Bloquear worktree"),
                                                 tr("Motivo del bloqueo (opcional) para «%1»:").arg(wt.path),
                                                 QLineEdit::Normal, QString(), &ok)
                               .trimmed();
    if (!ok)
        return;
    QStringList args{QStringLiteral("worktree"), QStringLiteral("lock")};
    if (!reason.isEmpty())
        args << QStringLiteral("--reason") << reason;
    args << wt.path;
    runGit(args, QStringLiteral("git worktree lock ") + wt.path);
}

void RepositoryView::unlockWorktree(const GitRepository::Locations::WorktreeInfo &wt)
{
    runGit({QStringLiteral("worktree"), QStringLiteral("unlock"), wt.path},
           QStringLiteral("git worktree unlock ") + wt.path);
}

void RepositoryView::pruneWorktrees()
{
    const auto answer = QMessageBox::question(
        this, tr("Podar worktrees"),
        tr("¿Eliminar de .git los enlaces de worktrees cuyo directorio ya no existe en disco?"));
    if (answer != QMessageBox::Yes)
        return;
    runGit({QStringLiteral("worktree"), QStringLiteral("prune")}, QStringLiteral("git worktree prune"));
}

void RepositoryView::repairWorktree(const QString &path)
{
    runGit({QStringLiteral("worktree"), QStringLiteral("repair"), QDir::cleanPath(path)},
           QStringLiteral("git worktree repair ") + path);
}

void RepositoryView::openSubmodule(const QString &path)
{
    // Sin .git propio, la carpeta pertenece al repositorio padre y abrirla volvería a este
    const QString dir = absolutePath(path);
    if (!QFileInfo::exists(QDir(dir).filePath(QStringLiteral(".git")))) {
        const auto answer = QMessageBox::question(
            this, tr("Submódulo sin inicializar"),
            tr("El submódulo «%1» todavía no está descargado.\n\n¿Inicializarlo ahora (git submodule update --init)?")
                .arg(path));
        if (answer == QMessageBox::Yes)
            runGit({QStringLiteral("submodule"), QStringLiteral("update"), QStringLiteral("--init"),
                    QStringLiteral("--progress"), QStringLiteral("--"), path},
                   QStringLiteral("git submodule update --init ") + path);
        return;
    }
    Q_EMIT openRepositoryRequested(dir);
}

void RepositoryView::showLocationMenu(const QPoint &pos)
{
    QTreeWidgetItem *item = m_locations->itemAt(pos);
    if (!item)
        return;
    if (!item->parent()) {
        if (item->data(0, IdRole).toString() == QLatin1String("worktrees"))
            showWorktreeGroupMenu(pos);
        return;
    }
    const int kind = item->data(0, RefKindRole).toInt();
    const QString name = item->data(0, IdRole).toString();
    const QString target = item->data(0, TargetRole).toString();
    QMenu menu(this);
    const QString current = m_repo.branchName();
    if (kind == RefBranch)
        menu.addAction(tr("Cambiar a «%1»").arg(name), this, [this, name] { checkout(name); });
    if (kind == RefRemoteBranch) {
        const QString remote = item->data(0, RemoteRole).toString();
        QAction *a = menu.addAction(tr("Cambiar a «%1» (rama local)").arg(name.mid(remote.size() + 1)), this,
                                    [this, name, remote] { checkoutRemoteBranch(name, remote); });
        a->setEnabled(!isBusy());
    }
    if ((kind == RefBranch || kind == RefRemoteBranch) && name != current && !m_repo.isHeadDetached())
        menu.addAction(tr("Fusionar «%1» en «%2»…").arg(name, current), this, [this, name] { showMergeOptions(name); });
    if (kind == RefOther && item->parent()->data(0, IdRole).toString() == QLatin1String("remotes")) {
        menu.addAction(tr("Fetch de «%1»").arg(name), this,
                       [this, name] { runGit({QStringLiteral("fetch"), QStringLiteral("--progress"), name}); });
        menu.addAction(tr("Fetch de «%1» con --prune").arg(name), this, [this, name] {
            runGit({QStringLiteral("fetch"), QStringLiteral("--progress"), QStringLiteral("--prune"), name});
        });
    }
    if (kind == RefSubmodule) {
        menu.addAction(tr("Abrir submódulo en una pestaña"), this, [this, name] { openSubmodule(name); });
        menu.addAction(tr("Abrir en el editor"), this, [this, name] { Q_EMIT openFolderRequested(absolutePath(name)); });
    }
    if (kind == RefWorktree) {
        const GitRepository::Locations::WorktreeInfo wt = worktreeFromItem(item);
        const QString path = wt.path.isEmpty() ? target : wt.path;
        const bool here = QDir::cleanPath(path) == QDir::cleanPath(m_repo.workdir());
        const bool busy = isBusy();
        if (!here)
            menu.addAction(tr("Abrir en una pestaña Git"), this, [this, path] { openWorktreePath(path); });
        menu.addAction(tr("Abrir en el editor"), this, [this, path] { Q_EMIT openFolderRequested(path); });
        menu.addAction(tr("Abrir en el explorador"), this, [path] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        });
        menu.addAction(tr("Abrir terminal aquí"), this, [this, path] { openWorktreeTerminal(path); });
        menu.addSeparator();
        if (!wt.isMain) {
            QAction *remove = menu.addAction(tr("Eliminar worktree…"), this, [this, wt] { removeWorktree(wt, false); });
            remove->setEnabled(!busy);
            QAction *force = menu.addAction(tr("Eliminar worktree a la fuerza…"),
                                          this, [this, wt] { removeWorktree(wt, true); });
            force->setEnabled(!busy);
            if (wt.locked)
                menu.addAction(tr("Desbloquear worktree"), this, [this, wt] { unlockWorktree(wt); })->setEnabled(!busy);
            else
                menu.addAction(tr("Bloquear worktree…"), this, [this, wt] { lockWorktree(wt); })->setEnabled(!busy);
            if (!wt.valid || wt.prunable) {
                menu.addAction(tr("Reparar worktree"), this, [this, path] { repairWorktree(path); })->setEnabled(!busy);
                if (wt.prunable)
                    menu.addAction(tr("Podar enlace administrativo"), this, [this, wt] {
                        runGit({QStringLiteral("worktree"), QStringLiteral("prune")},
                               QStringLiteral("git worktree prune"));
                    })->setEnabled(!busy);
            }
        }
        menu.addAction(tr("Copiar ruta"), this, [path] { QApplication::clipboard()->setText(path); });
    }
    if (kind == RefBranch) {
        menu.addSeparator();
        QAction *rename = menu.addAction(tr("Renombrar «%1»…").arg(name), this, [this, name] { renameBranch(name); });
        QAction *remove = menu.addAction(tr("Eliminar «%1»…").arg(name), this,
                                         [this, name, target] { deleteBranch(name, target); });
        rename->setEnabled(!isBusy());
        remove->setEnabled(!isBusy() && !(name == current && !m_repo.isHeadDetached()));
        if (!remove->isEnabled() && !isBusy()) {
            menu.setToolTipsVisible(true);
            remove->setToolTip(tr("No se puede eliminar la rama actual: cambia antes a otra."));
        }
    }
    // Rama remota: borrarla en el servidor (no la HEAD simbólica "origin/HEAD")
    if (kind == RefRemoteBranch) {
        const QString remote = item->data(0, RemoteRole).toString();
        const QString branch = name.mid(remote.size() + 1);
        if (!remote.isEmpty() && !branch.isEmpty() && branch != QLatin1String("HEAD")) {
            menu.addSeparator();
            QAction *remove = menu.addAction(tr("Eliminar «%1» en «%2»…").arg(branch, remote), this,
                                             [this, name, remote] { deleteRemoteBranch(name, remote); });
            remove->setEnabled(!isBusy());
        }
    }
    if (!menu.isEmpty())
        menu.addSeparator();
    if (!target.isEmpty()) {
        menu.addAction(tr("Mostrar commit"), this, [this, target] { selectCommit(target); });
        menu.addAction(tr("Copiar SHA"), this, [target] { QApplication::clipboard()->setText(target); });
    }
    if (!menu.isEmpty())
        menu.exec(m_locations->viewport()->mapToGlobal(pos));
}

void RepositoryView::renameBranch(const QString &branch)
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Renombrar rama"),
                                               tr("Nuevo nombre para «%1»:").arg(branch),
                                               QLineEdit::Normal, branch, &ok).trimmed();
    if (ok && !name.isEmpty() && name != branch)
        runGit({QStringLiteral("branch"), QStringLiteral("-m"), branch, name},
               QStringLiteral("git branch -m %1 %2").arg(branch, name));
}

void RepositoryView::deleteBranch(const QString &branch, const QString &target)
{
    // "git branch -d" se niega si la rama tiene commits que no están en HEAD; entonces se avisa y se usa -D
    const bool merged = m_repo.isAncestor(target, m_repo.headCommitId());
    QMessageBox::StandardButton answer;
    if (merged)
        answer = QMessageBox::question(this, tr("Eliminar rama"), tr("¿Eliminar la rama local «%1»?").arg(branch));
    else
        answer = QMessageBox::warning(
            this, tr("Eliminar rama"),
            tr("La rama «%1» tiene commits que no están en la rama actual. Si la eliminas, esos commits "
               "dejarán de verse en el historial.\n\n¿Eliminarla de todos modos?").arg(branch),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;
    const QString flag = merged ? QStringLiteral("-d") : QStringLiteral("-D");
    runGit({QStringLiteral("branch"), flag, branch}, QStringLiteral("git branch %1 %2").arg(flag, branch));
}

// Borra la rama en el remoto (git push <remote> --delete <rama>), tras confirmarlo:
// afecta a todos los que usan ese repositorio
void RepositoryView::deleteRemoteBranch(const QString &remoteBranch, const QString &remote)
{
    const QString branch = remoteBranch.mid(remote.size() + 1);
    QString text = tr("¿Eliminar la rama «%1» en el remoto «%2»?\n\n"
                      "Se borra en el servidor para todos los que usan este repositorio "
                      "(git push %2 --delete %1). Tu rama local, si existe, no se toca.")
                       .arg(branch, remote);
    if (m_repo.upstreamName() == remoteBranch)
        text += QStringLiteral("\n\n") + tr("Es la rama remota que sigue tu rama actual («%1»).").arg(m_repo.branchName());
    QMessageBox box(QMessageBox::Warning, tr("Eliminar rama remota"), text, QMessageBox::NoButton, this);
    QPushButton *remove = box.addButton(tr("Eliminar en el remoto"), QMessageBox::DestructiveRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != remove)
        return;
    runGit({QStringLiteral("push"), QStringLiteral("--progress"), remote, QStringLiteral("--delete"), branch},
           QStringLiteral("git push %1 --delete %2").arg(remote, branch));
}

void RepositoryView::checkout(const QString &branch)
{
    // Ya en esa rama: solo se alinean los submódulos
    if (branch == m_repo.branchName()) {
        const auto mode = askSubmoduleSwitch(
            branch, tr("Ya estás en la rama «%1». ¿Qué hago con los submódulos?").arg(branch), false);
        if (mode)
            applySubmoduleSwitch(*mode, branch);
        return;
    }
    const auto mode = askSubmoduleSwitch(branch, tr("¿Cambiar a la rama «%1»?").arg(branch), true);
    if (!mode)
        return;
    const bool ok = m_repo.checkoutBranch(branch);
    report(ok, tr("cambiar de rama (revisa que no haya cambios que entren en conflicto)"));
    if (ok)
        Q_EMIT statusMessage(tr("Ahora en la rama %1").arg(branch));
    m_workingSelected = true;
    reload();
    if (ok)
        applySubmoduleSwitch(*mode, branch);
}

void RepositoryView::report(bool ok, const QString &action)
{
    const QString time = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    appendLog(ok ? QStringLiteral("\n[%1] ✓ %2\n").arg(time, action)
                 : QStringLiteral("\n[%1] ✗ %2: %3\n").arg(time, action, m_repo.lastError()));
    if (!ok)
        QMessageBox::warning(this, tr("Git"), tr("No se pudo %1.\n\n%2").arg(action, m_repo.lastError()));
}

bool RepositoryView::eventFilter(QObject *watched, QEvent *event)
{
    // Ojo de mostrar/ocultar en Ubicaciones: se consume el clic entero para que no salte al
    // commit, no cambie de rama ni pliegue la fila
    if (m_locations && watched == m_locations->viewport()) {
        const QEvent::Type type = event->type();
        if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonRelease
            || type == QEvent::MouseButtonDblClick || type == QEvent::ToolTip) {
            const QPoint pos = type == QEvent::ToolTip ? static_cast<QHelpEvent *>(event)->pos()
                                                       : static_cast<QMouseEvent *>(event)->position().toPoint();
            QTreeWidgetItem *item = m_locations->itemAt(pos);
            if (item && item->data(0, HasEyeRole).toBool()
                && eyeRect(m_locations->visualItemRect(item)).contains(pos)) {
                if (type == QEvent::ToolTip) {
                    QToolTip::showText(static_cast<QHelpEvent *>(event)->globalPos(),
                                       item->data(0, HiddenRole).toBool() ? tr("Mostrar rama y sus commits")
                                                                          : tr("Ocultar rama y sus commits"),
                                       m_locations->viewport());
                } else if (type == QEvent::MouseButtonPress
                           && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
                    toggleRefVisibility(item);
                }
                return true;
            }
        }
    }
    // Ctrl+Enter en el mensaje confirma el commit
    if (event->type() == QEvent::KeyPress && watched->property("batcodeCommitBox").toBool()) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) && (ke->modifiers() & Qt::ControlModifier)) {
            QTimer::singleShot(0, this, &RepositoryView::doCommit);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

// ---------------------------------------------------------------------------
// Archivos: selección múltiple y menú contextual
// ---------------------------------------------------------------------------
namespace {

constexpr QChar kBlameSeparator(0x2502); // │

// Colorea la columna de blame (commit, autor, fecha, línea) de una vista de blame.
class BlameHighlighter : public QSyntaxHighlighter
{
public:
    using QSyntaxHighlighter::QSyntaxHighlighter;

protected:
    void highlightBlock(const QString &text) override
    {
        const Theme::Colors &c = Theme::colors();
        const int first = text.indexOf(kBlameSeparator);
        const int second = first >= 0 ? text.indexOf(kBlameSeparator, first + 1) : -1;
        if (second < 0)
            return;
        QTextCharFormat muted;
        muted.setForeground(c.muted);
        setFormat(0, second + 1, muted);
        QTextCharFormat sha;
        sha.setForeground(c.function);
        const int space = text.indexOf(QLatin1Char(' '));
        if (space > 0 && !text.startsWith(QLatin1Char(' ')))
            setFormat(0, space, sha);
    }
};

// Vista de solo lectura que avisa del doble clic en una línea.
class BlameView : public QPlainTextEdit
{
public:
    explicit BlameView(std::function<void(int)> onDoubleClick, QWidget *parent)
        : QPlainTextEdit(parent), m_onDoubleClick(std::move(onDoubleClick))
    {
        setReadOnly(true);
        setLineWrapMode(QPlainTextEdit::NoWrap);
        setFont(Theme::editorFont());
        setFrameShape(QFrame::NoFrame);
        QPalette p = palette();
        p.setColor(QPalette::Base, Theme::colors().background);
        setPalette(p);
    }

protected:
    void mouseDoubleClickEvent(QMouseEvent *e) override
    {
        m_onDoubleClick(cursorForPosition(e->position().toPoint()).blockNumber());
    }

private:
    std::function<void(int)> m_onDoubleClick;
};

QString plural(int n, const QString &one, const QString &many)
{
    return n == 1 ? one : many.arg(n);
}

} // namespace

QString RepositoryView::absolutePath(const QString &path) const
{
    return QDir(m_repo.workdir()).absoluteFilePath(path);
}

QList<RepositoryView::FileRef> RepositoryView::selectedFiles() const
{
    QList<FileRef> refs;
    for (int i = 0; i < m_files->count(); ++i) {
        const QListWidgetItem *item = m_files->item(i);
        if (!item->isSelected() || item->data(FilePathRole).toString().isEmpty())
            continue;
        const QString code = item->data(CodeRole).toString();
        refs.append({item->data(FilePathRole).toString(), item->data(SectionRole).toString(),
                     code.isEmpty() ? QChar() : code.at(0)});
    }
    return refs;
}

void RepositoryView::selectFileForMenu(const QString &key)
{
    // Clic derecho en un archivo del detalle: si ya forma parte de la selección se
    // conserva (para actuar sobre varios); si no, pasa a ser el único seleccionado.
    for (int i = 0; i < m_files->count(); ++i) {
        QListWidgetItem *item = m_files->item(i);
        if (item->data(KeyRole).toString() != key)
            continue;
        if (!item->isSelected()) {
            m_files->clearSelection();
            item->setSelected(true);
        }
        m_files->setCurrentItem(item, QItemSelectionModel::NoUpdate);
        return;
    }
}

void RepositoryView::showFileMenu(const QPoint &globalPos)
{
    const QList<FileRef> files = selectedFiles();
    if (files.isEmpty())
        return;
    const int n = int(files.size());
    const bool single = n == 1;
    const FileRef first = files.first();

    QList<FileRef> stageable, staged, discardable, onDisk;
    QStringList conflicted, inMerge;   // inMerge: archivos del directorio de trabajo durante un merge
    const bool merging = m_repo.isMerging();
    for (const FileRef &f : files) {
        if (f.section != QLatin1String("commit") && f.code == QLatin1Char('U')
            && !conflicted.contains(f.path))
            conflicted << f.path;
        if (merging && f.section != QLatin1String("commit") && f.code != QLatin1Char('?')
            && !inMerge.contains(f.path))
            inMerge << f.path;
        if (f.section == QLatin1String("staged"))
            staged << f;
        else if (f.section == QLatin1String("unstaged") || f.section == QLatin1String("untracked"))
            stageable << f;
        if (f.section == QLatin1String("unstaged") && f.code != QLatin1Char('?'))
            discardable << f;
        if (QFileInfo::exists(absolutePath(f.path)))
            onDisk << f;
    }

    QMenu menu(this);
    const QKeySequence stageKey(Qt::SHIFT | Qt::Key_Enter); // se muestra como "Shift+Enter"

    // --- Conflictos de merge (submenú, como en Sublime Merge) ---
    if (!conflicted.isEmpty() || !inMerge.isEmpty()) {
        QStringList resolved;   // en el merge pero ya sin conflicto
        for (const QString &p : inMerge)
            if (!conflicted.contains(p))
                resolved << p;
        QStringList restartable = conflicted;
        restartable << resolved;
        const bool hasConflicts = !conflicted.isEmpty();

        QMenu *sub = menu.addMenu(tr("Resolver conflictos"));
        QAction *tool = sub->addAction(tr("Abrir herramienta de merge externa"), this,
                                       [this, conflicted] { launchMergeTool(conflicted); });
        tool->setEnabled(hasConflicts);
        sub->addSeparator();
        sub->addAction(tr("Resolver usando 'Mío'"), this, [this, conflicted] { resolveConflicts(conflicted, false); })
            ->setEnabled(hasConflicts);
        sub->addAction(tr("Resolver usando 'Suyo'"), this, [this, conflicted] { resolveConflicts(conflicted, true); })
            ->setEnabled(hasConflicts);
        sub->addSeparator();
        sub->addAction(tr("Reiniciar merge"), this, [this, restartable] {
               report(m_repo.restartMerge(restartable), tr("reiniciar el merge del archivo"));
               m_workingSelected = true;
               reload();
           })->setEnabled(merging && !restartable.isEmpty());
        sub->addAction(tr("Marcar como resuelto"), this, [this, conflicted] {
               report(m_repo.stagePaths(conflicted), tr("marcar como resuelto"));
               m_workingSelected = true;
               reload();
           })->setEnabled(hasConflicts);
        sub->addAction(tr("Marcar como no resuelto"), this, [this, resolved] {
               report(m_repo.markUnresolved(resolved), tr("marcar como no resuelto"));
               m_workingSelected = true;
               reload();
           })->setEnabled(merging && !resolved.isEmpty());
        menu.addSeparator();
    }

    // --- Preparar / quitar / descartar / borrar ---
    if (!stageable.isEmpty()) {
        QAction *a = menu.addAction(plural(int(stageable.size()), tr("Preparar archivo"), tr("Preparar %1 archivos")),
                                    this, [this, stageable] { stageFiles(stageable, true); });
        a->setShortcut(stageKey);
    }
    if (!staged.isEmpty()) {
        QAction *a = menu.addAction(plural(int(staged.size()), tr("Quitar de preparados"),
                                           tr("Quitar %1 archivos de preparados")),
                                    this, [this, staged] { stageFiles(staged, false); });
        if (stageable.isEmpty())
            a->setShortcut(stageKey);
    }
    if (!discardable.isEmpty())
        menu.addAction(plural(int(discardable.size()), tr("Descartar cambios…"), tr("Descartar cambios de %1 archivos…")),
                       this, [this, discardable] { discardFiles(discardable); });
    if (first.section != QLatin1String("commit") && !onDisk.isEmpty())
        menu.addAction(plural(int(onDisk.size()), tr("Borrar archivo…"), tr("Borrar %1 archivos…")),
                       this, [this, onDisk] { deleteFiles(onDisk); });
    if (!menu.isEmpty())
        menu.addSeparator();

    // --- Historial y blame (un solo archivo) ---
    QAction *history = menu.addAction(tr("Historial del archivo"), this, [this, first] { showFileHistory(first.path); });
    history->setEnabled(single && first.code != QLatin1Char('?'));
    QAction *blame = menu.addAction(tr("Blame"), this, [this, first] { showBlame(first.path); });
    const bool hasHistory = first.code != QLatin1Char('?')
        && !(first.section == QLatin1String("staged") && first.code == QLatin1Char('A'));
    blame->setEnabled(single && hasHistory && onDisk.size() == 1);
    menu.addSeparator();

    // --- Abrir / copiar ---
    QAction *open = menu.addAction(plural(int(onDisk.size()), tr("Abrir en el editor…"), tr("Abrir %1 archivos en el editor…")),
                                   this, [this, onDisk] {
                                       for (const FileRef &f : onDisk)
                                           Q_EMIT openFileRequested(absolutePath(f.path));
                                   });
    open->setEnabled(!onDisk.isEmpty());
    menu.addAction(tr("Abrir carpeta contenedora…"), this, [this, first] { openContainingFolder(first.path); });
    menu.addAction(plural(n, tr("Copiar ruta del archivo"), tr("Copiar rutas de los %1 archivos")), this, [this, files] {
        QStringList paths;
        for (const FileRef &f : files)
            paths << QDir::toNativeSeparators(absolutePath(f.path));
        QApplication::clipboard()->setText(paths.join(QLatin1Char('\n')));
        Q_EMIT statusMessage(tr("Ruta copiada al portapapeles"));
    });
    menu.addAction(plural(n, tr("Copiar ruta relativa"), tr("Copiar rutas relativas")), this, [this, files] {
        QStringList paths;
        for (const FileRef &f : files)
            paths << f.path;
        QApplication::clipboard()->setText(paths.join(QLatin1Char('\n')));
        Q_EMIT statusMessage(tr("Ruta copiada al portapapeles"));
    });

    menu.exec(globalPos);
}

void RepositoryView::toggleStageSelected()
{
    QList<FileRef> toStage, toUnstage;
    for (const FileRef &f : selectedFiles()) {
        if (f.section == QLatin1String("staged"))
            toUnstage << f;
        else if (f.section != QLatin1String("commit"))
            toStage << f;
    }
    if (toStage.isEmpty() && toUnstage.isEmpty())
        return;
    QStringList stagePaths, unstagePaths;
    for (const FileRef &f : toStage)
        stagePaths << f.path;
    for (const FileRef &f : toUnstage)
        unstagePaths << f.path;
    bool ok = stagePaths.isEmpty() || m_repo.stagePaths(stagePaths);
    ok = (unstagePaths.isEmpty() || m_repo.unstagePaths(unstagePaths)) && ok;
    report(ok, tr("preparar o quitar los archivos"));
    reload();
}

void RepositoryView::stageHunk(const GitRepository::FileChange &file, int index)
{
    const QStringList hunks = GitRepository::splitPatchHunks(file.patch);
    if (index < 0 || index >= hunks.size())
        return;
    report(m_repo.applyHunk(file, hunks.at(index), true, false), tr("preparar bloque"));
    m_workingSelected = true;
    reload();
}

void RepositoryView::discardUnstagedHunk(const GitRepository::FileChange &file, int index)
{
    const QStringList hunks = GitRepository::splitPatchHunks(file.patch);
    if (index < 0 || index >= hunks.size())
        return;
    report(m_repo.applyHunk(file, hunks.at(index), false, true), tr("descartar bloque"));
    m_workingSelected = true;
    reload();
}

void RepositoryView::unstageHunk(const GitRepository::FileChange &file, int index)
{
    const QStringList hunks = GitRepository::splitPatchHunks(file.patch);
    if (index < 0 || index >= hunks.size())
        return;
    report(m_repo.applyHunk(file, hunks.at(index), true, true), tr("quitar bloque de preparados"));
    m_workingSelected = true;
    reload();
}

void RepositoryView::discardStagedHunk(const GitRepository::FileChange &file, int index)
{
    const QStringList hunks = GitRepository::splitPatchHunks(file.patch);
    if (index < 0 || index >= hunks.size())
        return;
    const QString hunk = hunks.at(index);
    bool ok = m_repo.applyHunk(file, hunk, true, true);
    if (ok)
        ok = m_repo.applyHunk(file, hunk, false, true);
    report(ok, tr("descartar bloque"));
    m_workingSelected = true;
    reload();
}

void RepositoryView::stageFiles(const QList<FileRef> &files, bool stage)
{
    QStringList paths;
    for (const FileRef &f : files)
        paths << f.path;
    const bool ok = paths.isEmpty() || (stage ? m_repo.stagePaths(paths) : m_repo.unstagePaths(paths));
    report(ok, stage ? tr("preparar") : tr("quitar de preparados"));
    reload();
}

void RepositoryView::resolveConflicts(const QStringList &paths, bool theirs)
{
    const bool ok = m_repo.resolveConflicts(paths, theirs);
    report(ok, theirs ? tr("usar sus cambios (theirs)") : tr("usar mis cambios (ours)"));
    if (ok)
        Q_EMIT statusMessage(plural(int(paths.size()), tr("Conflicto resuelto"), tr("%1 conflictos resueltos")));
    m_workingSelected = true;
    reload();
}

void RepositoryView::launchMergeTool(const QStringList &paths)
{
    if (paths.isEmpty())
        return;
    const QString git = GitRepository::gitExecutable();
    if (git.isEmpty()) {
        QMessageBox::warning(this, tr("Git"), tr("No se encontró git en el PATH"));
        return;
    }
    if (m_repo.configValue(QStringLiteral("merge.tool")).isEmpty()) {
        QMessageBox::information(
            this, tr("Herramienta de merge"),
            tr("No hay ninguna herramienta de merge configurada en Git.\n\n"
               "Configúrala desde una terminal, por ejemplo:\n"
               "git config --global merge.tool meld"));
        return;
    }
    QStringList args{QStringLiteral("mergetool"), QStringLiteral("--no-prompt"), QStringLiteral("--")};
    args << paths;
    const QString time = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    if (QProcess::startDetached(git, args, m_repo.workdir()))
        appendLog(QStringLiteral("\n[%1] git mergetool %2\n").arg(time, paths.join(QLatin1Char(' '))));
    else
        QMessageBox::warning(this, tr("Git"), tr("No se pudo abrir la herramienta de merge"));
}

void RepositoryView::discardFiles(const QList<FileRef> &files)
{
    constexpr int kMaxNames = 15;
    QStringList names;
    for (const FileRef &f : files) {
        if (names.size() == kMaxNames) {
            names << tr("… y %1 más").arg(files.size() - kMaxNames);
            break;
        }
        names << f.path;
    }
    const auto answer = QMessageBox::warning(
        this, tr("Descartar cambios"),
        tr("¿Descartar los cambios sin preparar de estos archivos?\n\n%1\n\nEsta acción no se puede deshacer.")
            .arg(names.join(QLatin1Char('\n'))),
        QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Discard)
        return;
    bool ok = true;
    for (const FileRef &f : files)
        ok = m_repo.discard(f.path) && ok;
    report(ok, tr("descartar"));
    reload();
}

void RepositoryView::deleteFiles(const QList<FileRef> &files)
{
    QStringList names;
    for (const FileRef &f : files)
        names << f.path;
    const auto answer = QMessageBox::question(
        this, tr("Borrar archivos"),
        tr("¿Mover a la papelera estos archivos?\n\n%1").arg(names.join(QLatin1Char('\n'))),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;
    QStringList failed;
    for (const FileRef &f : files)
        if (!QFile::moveToTrash(absolutePath(f.path)))
            failed << f.path;
    if (!failed.isEmpty())
        QMessageBox::warning(this, tr("Borrar archivos"),
                             tr("No se pudieron mover a la papelera:\n\n%1").arg(failed.join(QLatin1Char('\n'))));
    else
        Q_EMIT statusMessage(plural(int(files.size()), tr("Archivo movido a la papelera"),
                                    tr("%1 archivos movidos a la papelera")));
    reload();
}

void RepositoryView::openContainingFolder(const QString &path)
{
    const QString abs = absolutePath(path);
    const QFileInfo info(abs);
#ifdef Q_OS_WIN
    if (info.exists()) {
        // Abre el Explorador con el archivo seleccionado
        QProcess process;
        process.setProgram(QStringLiteral("explorer.exe"));
        process.setNativeArguments(QStringLiteral("/select,\"%1\"").arg(QDir::toNativeSeparators(abs)));
        if (process.startDetached())
            return;
    }
#endif
    QString dir = info.absolutePath();
    while (!QFileInfo(dir).isDir() && dir.size() > m_repo.workdir().size())
        dir = QFileInfo(dir).absolutePath();
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

QWidget *RepositoryView::backHeader(const QString &title, QWidget *parent)
{
    auto *bar = new QWidget(parent);
    bar->setAutoFillBackground(true);
    QPalette p = bar->palette();
    p.setColor(QPalette::Window, Theme::colors().backgroundAlt);
    bar->setPalette(p);
    auto *l = new QHBoxLayout(bar);
    l->setContentsMargins(10, 6, 10, 6);
    auto *back = new QToolButton(bar);
    back->setText(tr("← Volver"));
    connect(back, &QToolButton::clicked, this, &RepositoryView::showSelection);
    auto *label = new QLabel(title, bar);
    label->setTextFormat(Qt::RichText);
    l->addWidget(back);
    l->addSpacing(8);
    l->addWidget(label, 1);
    return bar;
}

void RepositoryView::showFileHistory(const QString &path)
{
    const QList<GitRepository::CommitInfo> history = m_repo.fileHistory(path);
    const QHash<QString, QStringList> labels = m_repo.refLabels();
    const QString head = m_repo.headCommitId();

    auto *content = new QWidget;
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(backHeader(tr("<b>Historial</b> de %1 &nbsp;<span style='color:%2'>%3</span>")
                                     .arg(path.toHtmlEscaped(), Theme::colors().muted.name(),
                                          plural(int(history.size()), tr("1 commit"), tr("%1 commits"))),
                                 content));

    if (history.isEmpty()) {
        auto *empty = mutedLabel(tr("Este archivo no aparece en ningún commit de la rama actual."), content);
        empty->setAlignment(Qt::AlignCenter);
        empty->setContentsMargins(0, 40, 0, 0);
        layout->addWidget(empty);
        layout->addStretch(1);
    } else {
        auto *list = new QListWidget(content);
        list->setItemDelegate(new CommitDelegate(list));
        list->setMouseTracking(true);
        list->setUniformItemSizes(true);
        list->setFrameShape(QFrame::NoFrame);
        for (const auto &ci : history) {
            auto *item = new QListWidgetItem(list);
            item->setData(KindRole, 1);
            item->setData(IdRole, ci.id);
            item->setData(SummaryRole, ci.summary);
            item->setData(AuthorRole, ci.author);
            item->setData(DateRole, formatDate(ci.time));
            item->setData(LabelsRole, labels.value(ci.id));
            item->setData(MergeRole, ci.parentCount > 1);
            item->setData(HeadRole, ci.id == head);
            item->setToolTip(tr("Clic para ver el commit completo"));
        }
        connect(list, &QListWidget::itemClicked, this,
                [this](QListWidgetItem *item) { selectCommit(item->data(IdRole).toString()); });
        layout->addWidget(list, 1);
    }
    setDetailWidget(content);
}

void RepositoryView::showBlame(const QString &path)
{
    const QList<GitRepository::BlameLine> lines = m_repo.blame(path);
    if (lines.isEmpty() && QFileInfo(absolutePath(path)).size() > 0) {
        report(false, tr("calcular el blame de %1").arg(path));
        return;
    }

    // Columna: SHA corto, autor, fecha y número de línea; solo al empezar cada bloque
    constexpr int kAuthorWidth = 16;
    const int numberWidth = int(QString::number(lines.size()).size());
    QStringList out;
    QStringList commitPerLine;
    QString previous = QStringLiteral("-");
    for (int i = 0; i < lines.size(); ++i) {
        const GitRepository::BlameLine &l = lines.at(i);
        QString info;
        if (l.commitId != previous) {
            if (l.commitId.isEmpty()) {
                info = tr("·······  sin confirmar");
            } else {
                QString author = l.author.left(kAuthorWidth);
                info = QStringLiteral("%1  %2  %3").arg(l.commitId.left(7), author.leftJustified(kAuthorWidth),
                                                        l.time.toString(QStringLiteral("yyyy-MM-dd")));
            }
        }
        const int infoWidth = 7 + 2 + kAuthorWidth + 2 + 10;
        out << QStringLiteral("%1 %2 %3 %4 %5")
                   .arg(info.leftJustified(infoWidth, QLatin1Char(' '), true), QString(kBlameSeparator),
                        QString::number(i + 1).rightJustified(numberWidth), QString(kBlameSeparator), l.text);
        commitPerLine << l.commitId;
        previous = l.commitId;
    }

    auto *content = new QWidget;
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(backHeader(tr("<b>Blame</b> de %1 &nbsp;<span style='color:%2'>doble clic en una línea para ver su commit</span>")
                                     .arg(path.toHtmlEscaped(), Theme::colors().muted.name()),
                                 content));
    auto *view = new BlameView([this, commitPerLine](int line) {
        if (line >= 0 && line < commitPerLine.size() && !commitPerLine.at(line).isEmpty())
            selectCommit(commitPerLine.at(line));
    }, content);
    new BlameHighlighter(view->document());
    view->setPlainText(out.join(QLatin1Char('\n')));
    layout->addWidget(view, 1);
    setDetailWidget(content);
}

// ---------------------------------------------------------------------------
// Operaciones remotas: pull, push, fetch, merge y otros comandos
// ---------------------------------------------------------------------------
namespace {

const char *kPullSetting = "git/pullCommand";
const char *kPushSetting = "git/pushCommand";

QString gitExecutable()
{
    QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
#ifdef Q_OS_WIN
    if (git.isEmpty()) {
        const QStringList candidates = {
            QStringLiteral("C:/Program Files/Git/cmd/git.exe"),
            QStringLiteral("C:/Program Files (x86)/Git/cmd/git.exe"),
            QDir::homePath() + QStringLiteral("/AppData/Local/Programs/Git/cmd/git.exe"),
            QDir::homePath() + QStringLiteral("/scoop/shims/git.exe"),
        };
        for (const QString &c : candidates)
            if (QFileInfo::exists(c))
                return c;
    }
#endif
    return git;
}

// Última línea útil de la salida de git (las de progreso terminan en \r)
QString lastLine(const QString &output)
{
    const QStringList lines = output.split(QRegularExpression(QStringLiteral("[\r\n]")), Qt::SkipEmptyParts);
    for (int i = lines.size() - 1; i >= 0; --i) {
        const QString l = lines.at(i).trimmed();
        if (!l.isEmpty() && !l.startsWith(QLatin1String("$ ")))
            return l;
    }
    return QString();
}

QToolButton *toolbarButton(const QString &text, const QString &tip, QWidget *parent)
{
    auto *b = new QToolButton(parent);
    b->setText(text);
    b->setToolTip(tip);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

// Para el aviso de error: la primera línea fatal:/error:/CONFLICT/rechazo, o la última
QString errorLine(const QString &output)
{
    const QStringList lines = output.split(QRegularExpression(QStringLiteral("[\r\n]")), Qt::SkipEmptyParts);
    for (const QString &raw : lines) {
        const QString l = raw.trimmed();
        if (l.startsWith(QLatin1String("fatal:")) || l.startsWith(QLatin1String("error:"))
            || l.startsWith(QLatin1String("CONFLICT")) || l.contains(QLatin1String("[rejected]")))
            return l;
    }
    return lastLine(output);
}

QString remoteUrl(const QString &workdir, const QString &remote, bool pushOnly)
{
    const QString program = gitExecutable();
    if (program.isEmpty())
        return QString();
    QStringList args{QStringLiteral("remote"), QStringLiteral("get-url")};
    if (pushOnly)
        args << QStringLiteral("--push");
    args << remote;
    QProcess git;
    git.setWorkingDirectory(workdir);
    git.start(program, args);
    if (!git.waitForFinished(5000) || git.exitStatus() != QProcess::NormalExit || git.exitCode() != 0)
        return QString();
    return QString::fromUtf8(git.readAllStandardOutput()).trimmed();
}

} // namespace

QWidget *RepositoryView::buildRemoteButtons(QWidget *parent)
{
    auto *box = new QWidget(parent);
    auto *l = new QHBoxLayout(box);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(0);

    const QString joinedLeft = QStringLiteral("QToolButton { border-top-right-radius:0; border-bottom-right-radius:0; }");
    const QString joinedRight = QStringLiteral(
        "QToolButton { border-top-left-radius:0; border-bottom-left-radius:0; border-left:none; padding:4px 5px; }");

    m_mergeButton = toolbarButton(tr("⇄ Merge"), tr("Fusionar otra rama en la actual (Ctrl+Alt+M)"), box);
    m_fetchButton = toolbarButton(tr("⟲ Fetch"), tr("Descargar cambios sin tocar tu rama (Ctrl+Alt+F)"), box);
    m_pullButton = toolbarButton(tr("↓ Pull"), QString(), box);
    m_pullMenuButton = toolbarButton(QStringLiteral("▾"), tr("Opciones de pull (Ctrl+Alt+Shift+P)"), box);
    m_pushButton = toolbarButton(tr("↑ Push"), QString(), box);
    m_pushMenuButton = toolbarButton(QStringLiteral("▾"), tr("Opciones de push (Ctrl+Alt+Shift+U)"), box);
    m_moreButton = toolbarButton(QStringLiteral("⋯"), tr("Más comandos de Git (Ctrl+Shift+P)"), box);
    m_pullButton->setStyleSheet(joinedLeft);
    m_pushButton->setStyleSheet(joinedLeft);
    m_pullMenuButton->setStyleSheet(joinedRight);
    m_pushMenuButton->setStyleSheet(joinedRight);

    connect(m_mergeButton, &QToolButton::clicked, this, &RepositoryView::showMergePalette);
    connect(m_fetchButton, &QToolButton::clicked, this, &RepositoryView::fetch);
    connect(m_pullButton, &QToolButton::clicked, this, &RepositoryView::pull);
    connect(m_pullMenuButton, &QToolButton::clicked, this, &RepositoryView::showPullOptions);
    connect(m_pushButton, &QToolButton::clicked, this, &RepositoryView::push);
    connect(m_pushMenuButton, &QToolButton::clicked, this, &RepositoryView::showPushOptions);
    connect(m_moreButton, &QToolButton::clicked, this, &RepositoryView::showCommandPalette);

    l->addWidget(m_mergeButton);
    l->addSpacing(6);
    l->addWidget(m_fetchButton);
    l->addSpacing(6);
    l->addWidget(m_pullButton);
    l->addWidget(m_pullMenuButton);
    l->addSpacing(6);
    l->addWidget(m_pushButton);
    l->addWidget(m_pushMenuButton);
    l->addSpacing(6);
    l->addWidget(m_moreButton);
    return box;
}

void RepositoryView::updateRemoteButtons()
{
    if (!m_pullButton)
        return;
    const bool busy = isBusy();
    const bool hasRemotes = !m_repo.remoteNames().isEmpty();
    int ahead = 0, behind = 0;
    const bool tracking = m_repo.aheadBehind(&ahead, &behind);

    m_pullButton->setText(behind > 0 ? tr("↓ Pull  %1").arg(behind) : tr("↓ Pull"));
    m_pushButton->setText(ahead > 0 ? tr("↑ Push  %1").arg(ahead) : tr("↑ Push"));
    const QSettings settings;
    const QString pullCmd = settings.value(QLatin1String(kPullSetting), QStringLiteral("pull")).toString();
    const QString pushCmd = settings.value(QLatin1String(kPushSetting), QStringLiteral("push")).toString();
    QString state;
    if (tracking)
        state = tr("\nRama remota: %1 · %2 por bajar, %3 por subir").arg(m_repo.upstreamName()).arg(behind).arg(ahead);
    else if (hasRemotes)
        state = tr("\nEsta rama aún no tiene rama remota");
    m_pullButton->setToolTip(tr("git %1 (Ctrl+Alt+P)").arg(pullCmd) + state);
    m_pushButton->setToolTip(tr("git %1 (Ctrl+Alt+U)").arg(pushCmd) + state);

    for (QToolButton *b : {m_pullButton, m_pullMenuButton, m_pushButton, m_pushMenuButton, m_fetchButton})
        b->setEnabled(!busy && hasRemotes);
    m_mergeButton->setEnabled(!busy);
    m_moreButton->setEnabled(!busy);
    // Que el texto (con los contadores) nunca se recorte
    for (QToolButton *b : {m_mergeButton, m_fetchButton, m_pullButton, m_pushButton})
        b->setMinimumWidth(b->sizeHint().width());
}

void RepositoryView::runGit(const QStringList &args, const QString &title, const QHash<QString, QString> &extraEnv)
{
    if (m_process) {
        QMessageBox::information(this, tr("Git"), tr("Espera a que termine «%1».").arg(m_runningTitle));
        return;
    }
    // Una actualización en segundo plano está leyendo (y quizá guardando) el índice: el comando
    // espera a que termine para no chocar con .git/index.lock
    if (m_loading) {
        QTimer::singleShot(100, this, [this, args, title, extraEnv] { runGit(args, title, extraEnv); });
        return;
    }
    const QString git = gitExecutable();
    if (git.isEmpty()) {
        QMessageBox::warning(this, tr("Git"),
                             tr("No se encontró el programa git.\n\n"
                                "Las operaciones remotas (pull, push, fetch…) usan tu instalación de Git "
                                "y sus credenciales. Instálalo desde https://git-scm.com y reinicia BatCode."));
        m_pendingSubmoduleSwitch = SubmoduleSwitch::None;
        m_submoduleQueue.clear();
        m_submoduleQueueActive = false;
        return;
    }

    const int run = ++m_runCounter;
    m_runningTitle = title.isEmpty() ? QStringLiteral("git ") + args.join(QLatin1Char(' ')) : title;
    m_commandOutput = QStringLiteral("$ git %1\n").arg(args.join(QLatin1Char(' ')));
    m_logOutputStart = int(m_commandOutput.size());
    m_lastExitCode = 0;
    appendLog(QStringLiteral("\n[%1] %2").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), m_commandOutput));

    m_process = new QProcess(this);
    m_process->setProgram(git);
    m_process->setArguments(args);
    m_process->setWorkingDirectory(m_repo.workdir());
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0")); // nunca esperar una contraseña en consola
    env.insert(QStringLiteral("GIT_MERGE_AUTOEDIT"), QStringLiteral("no"));  // merge sin abrir un editor
    env.insert(QStringLiteral("GIT_EDITOR"), QStringLiteral(":"));            // rebase --continue, etc. sin editor
    for (auto it = extraEnv.cbegin(); it != extraEnv.cend(); ++it)
        env.insert(it.key(), it.value());
    m_process->setProcessEnvironment(env);
#ifdef Q_OS_WIN
    // Sin ventana de consola
    m_process->setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments *a) { a->flags |= CREATE_NO_WINDOW; });
#endif

    const Theme::Colors &c = Theme::colors();
    QPalette p = m_outputBar->palette();
    p.setColor(QPalette::Window, c.panel);
    m_outputBar->setPalette(p);
    m_outputLabel->setText(QStringLiteral("<span style='color:%1'>⟳</span>&nbsp; <b>%2</b>…")
                               .arg(c.accent.name(), m_runningTitle.toHtmlEscaped()));
    m_outputDetails->setVisible(false);
    m_outputBar->show();

    connect(m_process, &QProcess::readyRead, this, [this] {
        m_commandOutput += QString::fromUtf8(m_process->readAll());
        flushCommandLog();
        const QString progress = lastLine(m_commandOutput);
        m_outputLabel->setText(QStringLiteral("<span style='color:%1'>⟳</span>&nbsp; <b>%2</b> &nbsp;<span style='color:%3'>%4</span>")
                                   .arg(Theme::colors().accent.name(), m_runningTitle.toHtmlEscaped(),
                                        Theme::colors().muted.name(), progress.toHtmlEscaped()));
    });
    connect(m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        m_commandOutput += QString::fromUtf8(m_process->readAll());
        m_lastExitCode = status == QProcess::NormalExit ? code : -1;
        finishCommand(status == QProcess::NormalExit && code == 0);
    });
    connect(m_process, &QProcess::errorOccurred, this, [this, run](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || run != m_runCounter || !m_process)
            return;
        m_commandOutput += tr("No se pudo ejecutar git: %1\n").arg(m_process->errorString());
        finishCommand(false);
    });

    updateRemoteButtons();
    m_process->start();
}

void RepositoryView::flushCommandLog()
{
    if (m_logOutputStart < m_commandOutput.size())
        appendLog(m_commandOutput.mid(m_logOutputStart));
    m_logOutputStart = int(m_commandOutput.size());
}

void RepositoryView::finishCommand(bool ok)
{
    if (!m_process)
        return;
    m_process->deleteLater();
    m_process = nullptr;
    const QString pushRetryBranch = std::exchange(m_pushRetryBranch, QString());
    flushCommandLog();
    if (!m_logView->document()->isEmpty() && !m_logView->toPlainText().endsWith(QLatin1Char('\n')))
        appendLog(QStringLiteral("\n"));
    appendLog(ok ? tr("✓ completado") + QLatin1Char('\n')
                 : (m_lastExitCode > 0 ? tr("✗ falló (código %1)").arg(m_lastExitCode) : tr("✗ falló"))
                       + QLatin1Char('\n'));

    const Theme::Colors &c = Theme::colors();
    const QString summary = ok ? lastLine(m_commandOutput) : errorLine(m_commandOutput);
    QPalette p = m_outputBar->palette();
    p.setColor(QPalette::Window, ok ? c.addedBg : c.removedBg);
    m_outputBar->setPalette(p);
    m_outputLabel->setText(QStringLiteral("<span style='color:%1'>%2</span>&nbsp; <b>%3</b> &nbsp;%4")
                               .arg((ok ? c.added : c.removed).name(), ok ? QStringLiteral("✓") : QStringLiteral("✗"),
                                    m_runningTitle.toHtmlEscaped(),
                                    (ok ? (summary.isEmpty() ? tr("completado") : summary)
                                        : (summary.isEmpty() ? tr("falló") : summary))
                                        .toHtmlEscaped()));
    m_outputDetails->setVisible(true);
    m_outputBar->show();
    if (ok) {
        // El aviso de éxito desaparece solo; el de error se queda hasta cerrarlo
        const int run = m_runCounter;
        QTimer::singleShot(8000, this, [this, run] {
            if (run == m_runCounter && !m_process)
                m_outputBar->hide();
        });
    }
    Q_EMIT statusMessage(ok ? tr("%1: completado").arg(m_runningTitle) : tr("%1: falló").arg(m_runningTitle));
    reload();
    Q_EMIT commandFinished(ok, m_commandOutput);

    // "has no upstream branch": git sugiere "git push --set-upstream <remoto> <rama>" (en
    // cualquier idioma); la primera línea es el comando que se ejecutó, no el aviso
    if (!ok && !pushRetryBranch.isEmpty() && pushRetryBranch == m_repo.branchName()
        && m_commandOutput.section(QLatin1Char('\n'), 1).contains(QLatin1String("--set-upstream"))) {
        Q_EMIT statusMessage(tr("La rama «%1» no tiene rama remota: se publica con --set-upstream").arg(pushRetryBranch));
        QTimer::singleShot(0, this, [this, pushRetryBranch] { pushSetUpstream(pushRetryBranch); });
        return;
    }

    // Cambio de rama terminado: ahora los submódulos, según lo elegido
    const SubmoduleSwitch mode = std::exchange(m_pendingSubmoduleSwitch, SubmoduleSwitch::None);
    const QString switchedTo = std::exchange(m_pendingSubmoduleBranch, QString());
    if (ok && mode != SubmoduleSwitch::None) {
        applySubmoduleSwitch(mode, switchedTo);
        return;
    }
    if (m_submoduleQueueActive) {
        if (!ok)
            m_submoduleFailures << QStringLiteral("%1: %2").arg(m_runningTitle, errorLine(m_commandOutput));
        QTimer::singleShot(0, this, &RepositoryView::runNextSubmoduleSwitch);
    }
}

QStringList RepositoryView::initializedSubmodules() const
{
    QStringList dirs;
    for (const QString &path : m_repo.locations().submodules) {
        const QString dir = absolutePath(path);
        if (QFileInfo::exists(QDir(dir).filePath(QStringLiteral(".git"))))
            dirs << dir;
    }
    return dirs;
}

std::optional<RepositoryView::SubmoduleSwitch>
RepositoryView::askSubmoduleSwitch(const QString &branch, const QString &question, bool confirmWithoutSubmodules)
{
    const QStringList submodules = initializedSubmodules();
    if (submodules.isEmpty()) {
        if (confirmWithoutSubmodules
            && QMessageBox::question(this, tr("Cambiar de rama"), question) != QMessageBox::Yes)
            return std::nullopt;
        return SubmoduleSwitch::None;
    }

    QStringList following;
    for (const QStringList &args : submoduleSwitchCommands(branch))
        following << QDir(m_repo.workdir()).relativeFilePath(args.at(1));

    QMessageBox box(QMessageBox::Question, tr("Cambiar de rama"), question, QMessageBox::Cancel, this);
    box.setInformativeText(
        tr("Este repositorio tiene %1 submódulo(s).\n\n"
           "• Cambiar también los submódulos: los que tienen una rama «%2» cambian a ella (%3); "
           "el resto se queda como está.\n\n"
           "• Solo el proyecto: los submódulos se ponen en el commit que registra «%2» "
           "(git submodule update).")
            .arg(submodules.size())
            .arg(branch, following.isEmpty() ? tr("ahora mismo ninguno") : following.join(QStringLiteral(", "))));
    QPushButton *recursive = box.addButton(tr("Cambiar también los submódulos"), QMessageBox::AcceptRole);
    QPushButton *projectOnly = box.addButton(tr("Solo el proyecto"), QMessageBox::AcceptRole);
    box.setDefaultButton(following.isEmpty() ? projectOnly : recursive);
    box.exec();
    if (box.clickedButton() == recursive)
        return SubmoduleSwitch::FollowBranch;
    if (box.clickedButton() == projectOnly)
        return SubmoduleSwitch::RecordedCommit;
    return std::nullopt;
}

void RepositoryView::applySubmoduleSwitch(SubmoduleSwitch mode, const QString &branch)
{
    if (mode == SubmoduleSwitch::FollowBranch)
        switchSubmodulesTo(branch);
    else if (mode == SubmoduleSwitch::RecordedCommit && !isBusy())
        runGit({QStringLiteral("submodule"), QStringLiteral("update"), QStringLiteral("--recursive")},
               QStringLiteral("git submodule update --recursive"));
}

// Submódulos con una rama llamada `branch` (local, o en su remoto) que aún no están en ella
QList<QStringList> RepositoryView::submoduleSwitchCommands(const QString &branch) const
{
    QList<QStringList> commands;
    for (const QString &dir : initializedSubmodules()) {
        GitRepository sub;
        if (!sub.open(dir) || QDir::cleanPath(sub.workdir()) != QDir::cleanPath(dir))
            continue;
        if (!sub.isHeadDetached() && sub.branchName() == branch)
            continue;
        if (!sub.resolveCommit(QStringLiteral("refs/heads/") + branch).isEmpty()) {
            commands << QStringList{QStringLiteral("-C"), dir, QStringLiteral("switch"), branch};
            continue;
        }
        for (const QString &remote : sub.remoteNames())
            if (!sub.resolveCommit(QStringLiteral("refs/remotes/%1/%2").arg(remote, branch)).isEmpty()) {
                commands << QStringList{QStringLiteral("-C"), dir, QStringLiteral("switch"), QStringLiteral("--track"),
                                        remote + QLatin1Char('/') + branch};
                break;
            }
    }
    return commands;
}

void RepositoryView::switchSubmodulesTo(const QString &branch)
{
    if (isBusy() || m_submoduleQueueActive)
        return;
    m_submoduleQueue = submoduleSwitchCommands(branch);
    if (m_submoduleQueue.isEmpty())
        return;
    m_submoduleQueueActive = true;
    m_submoduleQueueBranch = branch;
    m_submoduleQueueTotal = int(m_submoduleQueue.size());
    m_submoduleFailures.clear();
    runNextSubmoduleSwitch();
}

void RepositoryView::switchBranchWithGit(const QStringList &args, const QString &title, const QString &branch,
                                         SubmoduleSwitch mode)
{
    if (!isBusy()) {
        m_pendingSubmoduleSwitch = mode;
        m_pendingSubmoduleBranch = branch;
    }
    runGit(args, title);
}

void RepositoryView::runNextSubmoduleSwitch()
{
    if (m_submoduleQueue.isEmpty()) {
        m_submoduleQueueActive = false;
        const int done = m_submoduleQueueTotal - int(m_submoduleFailures.size());
        Q_EMIT statusMessage(tr("Submódulos en «%1»: %2 de %3").arg(m_submoduleQueueBranch).arg(done).arg(m_submoduleQueueTotal));
        if (!m_submoduleFailures.isEmpty())
            QMessageBox::warning(this, tr("Submódulos"),
                                 tr("Algunos submódulos no pudieron cambiar a «%1» y se quedaron como estaban:\n\n%2")
                                     .arg(m_submoduleQueueBranch, m_submoduleFailures.join(QLatin1Char('\n'))));
        return;
    }
    const QStringList args = m_submoduleQueue.takeFirst();
    const QString path = QDir(m_repo.workdir()).relativeFilePath(args.at(1));
    runGit(args, tr("Submódulo %1: git %2").arg(path, args.mid(2).join(QLatin1Char(' '))));
}

void RepositoryView::showCommandOutput()
{
    QDialog dialog(this);
    dialog.setWindowTitle(m_runningTitle);
    dialog.resize(820, 460);
    auto *text = new QPlainTextEdit(&dialog);
    text->setReadOnly(true);
    text->setFont(Theme::editorFont());
    QString cleaned = m_commandOutput;
    cleaned.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    // De las líneas de progreso (separadas por \r) se conserva solo la última
    QStringList lines;
    for (const QString &line : cleaned.split(QLatin1Char('\n')))
        lines << line.section(QLatin1Char('\r'), -1);
    text->setPlainText(lines.join(QLatin1Char('\n')));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(text, 1);
    layout->addWidget(buttons);
    dialog.exec();
}

void RepositoryView::pull()
{
    if (m_repo.upstreamName().isEmpty()) {
        QMessageBox::information(this, tr("Pull"),
                                 tr("La rama «%1» no tiene rama remota.\n\nUsa Push para publicarla, "
                                    "o elige un fetch en las opciones de pull.").arg(m_repo.branchName()));
        return;
    }
    const QString command = QSettings().value(QLatin1String(kPullSetting), QStringLiteral("pull")).toString();
    QStringList args = command.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    args.insert(1, QStringLiteral("--progress"));
    runGit(args, QStringLiteral("git ") + command);
}

void RepositoryView::fetch()
{
    runGit({QStringLiteral("fetch"), QStringLiteral("--progress")}, QStringLiteral("git fetch"));
}

void RepositoryView::push()
{
    if (m_repo.isHeadDetached()) {
        QMessageBox::information(this, tr("Push"), tr("No hay ninguna rama activa (HEAD desacoplado)."));
        return;
    }
    const QString branch = m_repo.branchName();
    if (m_repo.upstreamName().isEmpty()) {
        pushSetUpstream(branch);
        return;
    }
    const QString command = QSettings().value(QLatin1String(kPushSetting), QStringLiteral("push")).toString();
    if (command.contains(QLatin1String("--force"))) {
        const auto answer = QMessageBox::warning(
            this, tr("Push forzado"),
            tr("El botón Push está configurado como «git %1».\n\nPuede sobrescribir commits del remoto. ¿Continuar?")
                .arg(command),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes)
            return;
    }
    QStringList args = command.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    args.insert(1, QStringLiteral("--progress"));
    runGit(args, QStringLiteral("git ") + command);
    if (isBusy())
        m_pushRetryBranch = branch;
}

void RepositoryView::pushSetUpstream(const QString &branch)
{
    const QStringList remotes = m_repo.remoteNames();
    if (remotes.isEmpty()) {
        QMessageBox::information(this, tr("Push"), tr("El repositorio no tiene ningún remoto configurado."));
        return;
    }
    const QString remote = remotes.contains(QLatin1String("origin")) ? QStringLiteral("origin") : remotes.first();
    runGit({QStringLiteral("push"), QStringLiteral("--progress"), QStringLiteral("--set-upstream"), remote, branch},
           QStringLiteral("git push --set-upstream %1 %2").arg(remote, branch));
}

void RepositoryView::showPullOptions()
{
    const bool tracking = !m_repo.upstreamName().isEmpty();
    struct Option {
        const char *command;
        QString description;
        bool isPull;
    };
    const QList<Option> options = {
        {"pull", tr("Descarga los cambios del remoto y los fusiona en la rama actual"), true},
        {"pull --ff-only", tr("Descarga los cambios y solo avanza la rama si no hace falta fusionar"), true},
        {"pull --rebase", tr("Descarga los cambios y reaplica tus commits encima"), true},
        {"pull --rebase --autostash", tr("Guarda los cambios sin confirmar antes de pull --rebase y los recupera después"), true},
        {"fetch", tr("Descarga los cambios del remoto sin tocar tu rama"), false},
        {"fetch --tags", tr("Descarga los cambios del remoto, incluidas todas las etiquetas"), false},
        {"fetch --prune", tr("Descarga los cambios y borra las ramas remotas que ya no existen"), false},
        {"fetch --all", tr("Descarga los cambios de todos los remotos"), false},
    };
    QList<GitCommandPalette::Item> items;
    for (const Option &o : options) {
        const QString command = QString::fromLatin1(o.command);
        GitCommandPalette::Item item;
        item.command = command;
        item.description = o.description;
        item.enabled = !o.isPull || tracking;
        const bool isPull = o.isPull;
        item.action = [this, command, isPull] {
            if (isPull) // la opción elegida pasa a ser la del botón Pull
                QSettings().setValue(QLatin1String(kPullSetting), command);
            QStringList args = command.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            args.insert(1, QStringLiteral("--progress"));
            runGit(args, QStringLiteral("git ") + command);
            updateRemoteButtons();
        };
        items << item;
    }
    auto *palette = new GitCommandPalette(tr("Pull"), tr("Opciones de pull (la elegida queda como la del botón)"), items, this);
    palette->setCurrentCommand(QSettings().value(QLatin1String(kPullSetting), QStringLiteral("pull")).toString());
    palette->popup(this);
}

void RepositoryView::showPushOptions()
{
    const bool detached = m_repo.isHeadDetached();
    const bool tracking = !m_repo.upstreamName().isEmpty();
    const QString branch = m_repo.branchName();

    QList<GitCommandPalette::Item> items;
    auto add = [&](const QString &command, const QString &description, bool enabled, bool remember, bool confirmForce) {
        GitCommandPalette::Item item;
        item.command = command;
        item.description = description;
        item.enabled = enabled && !detached;
        item.action = [this, command, remember, confirmForce] {
            if (confirmForce) {
                const auto answer = QMessageBox::warning(
                    this, tr("Push forzado"),
                    tr("«git %1» puede sobrescribir commits del remoto si alguien más los subió.\n\n¿Continuar?")
                        .arg(command),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
                if (answer != QMessageBox::Yes)
                    return;
            }
            if (remember)
                QSettings().setValue(QLatin1String(kPushSetting), command);
            QStringList args = command.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            args.insert(1, QStringLiteral("--progress"));
            runGit(args, QStringLiteral("git ") + command);
            if (isBusy() && (command == QLatin1String("push") || command == QLatin1String("push --follow-tags")))
                m_pushRetryBranch = m_repo.branchName();
            updateRemoteButtons();
        };
        items << item;
    };
    add(QStringLiteral("push"), tr("Envía los commits de la rama actual a su rama remota"), tracking, true, false);
    for (const QString &remote : m_repo.remoteNames())
        add(QStringLiteral("push --set-upstream %1 %2").arg(remote, branch),
            tr("Publica la rama en «%1» y la enlaza como su rama remota").arg(remote), true, false, false);
    add(QStringLiteral("push --force-with-lease"),
        tr("Sobrescribe la rama remota solo si nadie más la ha cambiado (tras un rebase)"), tracking, false, true);
    add(QStringLiteral("push --follow-tags"), tr("Envía los commits y las etiquetas anotadas que apuntan a ellos"),
        tracking, true, false);
    add(QStringLiteral("push --tags"), tr("Envía todas las etiquetas locales"), true, false, false);

    auto *palette = new GitCommandPalette(tr("Push"), tr("Opciones de push"), items, this);
    palette->setCurrentCommand(QSettings().value(QLatin1String(kPushSetting), QStringLiteral("push")).toString());
    palette->popup(this);
}

QStringList RepositoryView::mergeableBranches(QStringList *descriptions) const
{
    QStringList names;
    const QString current = m_repo.branchName();
    const GitRepository::Locations loc = m_repo.locations();
    for (const auto &b : loc.branches) {
        if (b.name == current)
            continue;
        names << b.name;
        descriptions->append(tr("rama local"));
    }
    for (auto it = loc.remotes.cbegin(); it != loc.remotes.cend(); ++it)
        for (const auto &b : it.value()) {
            names << b.name;
            descriptions->append(tr("rama remota de «%1»").arg(it.key()));
        }
    return names;
}

void RepositoryView::showMergePalette()
{
    if (m_repo.isHeadDetached()) {
        QMessageBox::information(this, tr("Merge"), tr("No hay ninguna rama activa (HEAD desacoplado)."));
        return;
    }
    QStringList descriptions;
    const QStringList branches = mergeableBranches(&descriptions);
    QList<GitCommandPalette::Item> items;
    for (int i = 0; i < branches.size(); ++i) {
        const QString branch = branches.at(i);
        items.append({branch, descriptions.at(i), [this, branch] { showMergeOptions(branch); }, true});
    }
    if (items.isEmpty()) {
        QMessageBox::information(this, tr("Merge"), tr("No hay otras ramas que fusionar."));
        return;
    }
    auto *palette = new GitCommandPalette(tr("Merge"), tr("Rama que se fusionará en «%1»").arg(m_repo.branchName()),
                                          items, this);
    palette->popup(this);
}

void RepositoryView::showMergeOptions(const QString &branch)
{
    const QString current = m_repo.branchName();
    QList<GitCommandPalette::Item> items;
    auto add = [&](const QStringList &flags, const QString &description) {
        QStringList args = {QStringLiteral("merge")};
        args << flags;
        const QString shown = (args + QStringList{branch}).join(QLatin1Char(' '));
        if (!flags.contains(QLatin1String("--squash")))
            args << QStringLiteral("--no-edit");
        args << branch;
        items.append({shown, description, [this, args, shown] { runGit(args, QStringLiteral("git ") + shown); }, true});
    };
    add({}, tr("Fusiona «%1» en «%2» (avance rápido si es posible)").arg(branch, current));
    add({QStringLiteral("--no-ff")}, tr("Fusiona creando siempre un commit de merge"));
    add({QStringLiteral("--ff-only")}, tr("Solo avanza «%1» si no hace falta fusionar").arg(current));
    add({QStringLiteral("--squash")}, tr("Deja los cambios de «%1» preparados, sin hacer commit").arg(branch));
    auto *palette = new GitCommandPalette(tr("Merge"), tr("Opciones para fusionar «%1» en «%2»").arg(branch, current),
                                          items, this);
    palette->popup(this);
}

void RepositoryView::showSwitchPalette()
{
    const QString current = m_repo.branchName();
    QList<GitCommandPalette::Item> items;
    for (const auto &b : m_repo.locations().branches) {
        if (b.name == current)
            continue;
        const QString name = b.name;
        items.append({name, tr("rama local"), [this, name] {
                          const auto mode = askSubmoduleSwitch(name, tr("¿Cambiar a la rama «%1»?").arg(name), false);
                          if (mode)
                              switchBranchWithGit({QStringLiteral("switch"), name}, QStringLiteral("git switch ") + name,
                                                  name, *mode);
                      }, true});
    }
    if (items.isEmpty()) {
        QMessageBox::information(this, tr("Cambiar de rama"), tr("No hay otras ramas locales."));
        return;
    }
    auto *palette = new GitCommandPalette(tr("Switch"), tr("Rama a la que cambiar"), items, this);
    palette->popup(this);
}

void RepositoryView::createBranch()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Crear rama"),
                                               tr("Nombre de la nueva rama (se crea desde «%1» y se cambia a ella):")
                                                   .arg(m_repo.branchName()),
                                               QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    const auto mode = askSubmoduleSwitch(name, tr("¿Crear la rama «%1» y cambiar a ella?").arg(name), false);
    if (mode)
        switchBranchWithGit({QStringLiteral("switch"), QStringLiteral("-c"), name}, QStringLiteral("git switch -c ") + name,
                            name, *mode);
}

void RepositoryView::changeRemoteUrl()
{
    const QString remote = QStringLiteral("origin");
    if (isBusy()) {
        QMessageBox::information(this, tr("Git"), tr("Espera a que termine «%1».").arg(m_runningTitle));
        return;
    }
    if (!m_repo.remoteNames().contains(remote)) {
        QMessageBox::information(this, tr("Cambiar URL de origin"),
                                 tr("Este repositorio no tiene un remoto llamado «origin»."));
        return;
    }
    const QString fetchUrl = remoteUrl(m_repo.workdir(), remote, false);
    const QString pushUrl = remoteUrl(m_repo.workdir(), remote, true);
    bool ok = false;
    const QString url = QInputDialog::getText(this, tr("Cambiar URL de origin"),
                                              tr("Nueva URL de «origin» (fetch y push):"), QLineEdit::Normal, fetchUrl,
                                              &ok)
                            .trimmed();
    if (!ok || url.isEmpty() || (url == fetchUrl && url == pushUrl))
        return;

    runGitChain({
        {QStringLiteral("remote"), QStringLiteral("set-url"), remote, url},
        {QStringLiteral("remote"), QStringLiteral("set-url"), QStringLiteral("--push"), remote, url},
        {QStringLiteral("remote"), QStringLiteral("-v")},
    });
}

// Cada comando empieza cuando el anterior termina bien; si uno falla, los siguientes no se ejecutan
void RepositoryView::runGitChain(QList<QStringList> commands)
{
    if (commands.isEmpty())
        return;
    const QStringList args = commands.takeFirst();
    QMetaObject::Connection next;
    if (!commands.isEmpty()) {
        next = connect(this, &RepositoryView::commandFinished, this,
                       [this, commands](bool ok, const QString &) {
                           if (ok)
                               QTimer::singleShot(0, this, [this, commands] { runGitChain(commands); });
                       },
                       Qt::SingleShotConnection);
    }
    runGit(args);
    if (!isBusy())
        disconnect(next);
}

void RepositoryView::showCommandPalette()
{
    const bool hasRemotes = !m_repo.remoteNames().isEmpty();
    const bool hasOrigin = m_repo.remoteNames().contains(QLatin1String("origin"));
    const bool tracking = !m_repo.upstreamName().isEmpty();
    const bool detached = m_repo.isHeadDetached();
    auto run = [this](const QStringList &args) {
        return [this, args] { runGit(args); };
    };
    const QList<GitCommandPalette::Item> items = {
        {tr("Pull"), tr("Ejecuta la opción de pull del botón (Ctrl+Alt+P)"), [this] { pull(); }, tracking},
        {tr("Pull…"), tr("Elegir una opción de pull o fetch (Ctrl+Alt+Shift+P)"), [this] { showPullOptions(); }, hasRemotes},
        {tr("Push"), tr("Envía los commits a la rama remota (Ctrl+Alt+U)"), [this] { push(); }, hasRemotes && !detached},
        {tr("Push…"), tr("Elegir una opción de push (Ctrl+Alt+Shift+U)"), [this] { showPushOptions(); }, hasRemotes},
        {QStringLiteral("fetch"), tr("Descarga los cambios del remoto (Ctrl+Alt+F)"), [this] { fetch(); }, hasRemotes},
        {QStringLiteral("fetch --all --prune"), tr("Descarga de todos los remotos y borra las ramas remotas eliminadas"),
         run({QStringLiteral("fetch"), QStringLiteral("--progress"), QStringLiteral("--all"), QStringLiteral("--prune")}), hasRemotes},
        {QStringLiteral("remote set-url origin"), tr("Cambia la URL de fetch y de push de «origin» y muestra git remote -v"),
         [this] { changeRemoteUrl(); }, hasOrigin},
        {tr("Merge…"), tr("Fusionar otra rama en la actual (Ctrl+Alt+M)"), [this] { showMergePalette(); }, !detached},
        {tr("Cambiar de rama…"), tr("git switch a otra rama local"), [this] { showSwitchPalette(); }, true},
        {tr("Crear rama…"), tr("git switch -c: nueva rama desde la actual"), [this] { createBranch(); }, true},
        {QStringLiteral("stash"), tr("Guarda los cambios sin confirmar (incluidos los nuevos) y limpia el directorio"),
         run({QStringLiteral("stash"), QStringLiteral("push"), QStringLiteral("--include-untracked")}), true},
        {QStringLiteral("stash pop"), tr("Recupera el último stash y lo elimina"), run({QStringLiteral("stash"), QStringLiteral("pop")}), true},
        {QStringLiteral("merge --abort"), tr("Cancela un merge con conflictos y vuelve al estado anterior"),
         run({QStringLiteral("merge"), QStringLiteral("--abort")}), true},
        {QStringLiteral("rebase --continue"), tr("Continúa un rebase después de resolver los conflictos"),
         run({QStringLiteral("rebase"), QStringLiteral("--continue")}), true},
        {QStringLiteral("rebase --abort"), tr("Cancela el rebase en curso"), run({QStringLiteral("rebase"), QStringLiteral("--abort")}), true},
        {tr("Optimizar repositorio…"),
         tr("Activa core.fsmonitor y core.untrackedCache: git status mucho más rápido en repositorios grandes"),
         [this] { optimizeRepository(); }, true},
    };
    auto *palette = new GitCommandPalette(tr("Git"), tr("Buscar un comando…"), items, this);
    palette->popup(this);
}

// Repositorios grandes: con fsmonitor, git vigila los cambios en lugar de recorrer todo el disco
// en cada git status; con untrackedCache recuerda las carpetas sin archivos nuevos
void RepositoryView::optimizeRepository()
{
    const bool fsmonitor = m_repo.configValue(QStringLiteral("core.fsmonitor")) == QLatin1String("true");
    const bool untracked = m_repo.configValue(QStringLiteral("core.untrackedCache")) == QLatin1String("true");
    if (fsmonitor && untracked) {
        const auto answer = QMessageBox::question(
            this, tr("Optimizar repositorio"),
            tr("«%1» ya está optimizado (core.fsmonitor y core.untrackedCache activados).\n\n"
               "¿Quieres desactivarlo y volver a la configuración normal?")
                .arg(m_repo.displayName()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer == QMessageBox::Yes)
            runGitChain({{QStringLiteral("config"), QStringLiteral("--unset"), QStringLiteral("core.fsmonitor")},
                         {QStringLiteral("config"), QStringLiteral("--unset"), QStringLiteral("core.untrackedCache")}});
        return;
    }

    // El monitor integrado de git existe desde la 2.37 (Windows y macOS)
    bool monitorSupported = false;
    {
        QProcess git;
        const QString program = gitExecutable();
        git.start(program.isEmpty() ? QStringLiteral("git") : program, {QStringLiteral("--version")});
        if (git.waitForFinished(5000)) {
            const QRegularExpression re(QStringLiteral("(\\d+)\\.(\\d+)"));
            const QRegularExpressionMatch m = re.match(QString::fromUtf8(git.readAllStandardOutput()));
            if (m.hasMatch()) {
                const int major = m.captured(1).toInt(), minor = m.captured(2).toInt();
                monitorSupported = major > 2 || (major == 2 && minor >= 37);
            }
        }
#if !defined(Q_OS_WIN) && !defined(Q_OS_MACOS)
        monitorSupported = false;   // en Linux git no trae monitor integrado
#endif
    }

    QString text = tr("Esto cambia la configuración de Git de «%1» (solo de este repositorio):\n\n")
                       .arg(m_repo.displayName());
    if (monitorSupported)
        text += tr("• core.fsmonitor = true: un proceso de git vigila la carpeta y git status no tiene que "
                   "recorrer todo el disco.\n");
    text += tr("• core.untrackedCache = true: git recuerda las carpetas sin archivos nuevos.\n\n"
               "Afecta también a git en la consola y a otros programas. Se puede deshacer desde aquí mismo.");
    if (!monitorSupported)
        text += tr("\n\n(Tu versión de git no tiene monitor integrado: actualízala a la 2.37 o posterior para "
                   "activar también core.fsmonitor.)");
    if (QMessageBox::question(this, tr("Optimizar repositorio"), text, QMessageBox::Yes | QMessageBox::Cancel,
                              QMessageBox::Yes)
        != QMessageBox::Yes)
        return;
    QList<QStringList> commands;
    if (monitorSupported)
        commands << QStringList{QStringLiteral("config"), QStringLiteral("core.fsmonitor"), QStringLiteral("true")};
    commands << QStringList{QStringLiteral("config"), QStringLiteral("core.untrackedCache"), QStringLiteral("true")};
    // Primera pasada: deja el índice al día (lo lento se hace una vez, aquí)
    commands << QStringList{QStringLiteral("status"), QStringLiteral("--porcelain")};
    runGitChain(commands);
}

// ---------------------------------------------------------------------------
// Secciones de cambios: plegar / desplegar y menú contextual
// ---------------------------------------------------------------------------
void RepositoryView::toggleSection(const QString &id)
{
    if (!m_collapsedSections.remove(id))
        m_collapsedSections.insert(id);
    showWorkingDirectory();
}

void RepositoryView::setAllSectionsCollapsed(bool collapsed)
{
    m_collapsedSections.clear();
    if (collapsed)
        for (auto it = m_sectionFiles.cbegin(); it != m_sectionFiles.cend(); ++it)
            m_collapsedSections.insert(it.key());
    showWorkingDirectory();
}

void RepositoryView::showSectionMenu(const QString &id, const QPoint &globalPos)
{
    const QList<FileRef> files = m_sectionFiles.value(id);
    if (files.isEmpty())
        return;
    const int n = int(files.size());
    QMenu menu(this);
    if (id == QLatin1String("unstaged")) {
        menu.addAction(plural(n, tr("Preparar 1 archivo modificado"), tr("Preparar %1 archivos modificados")),
                       this, [this, files] { stageFiles(files, true); });
        menu.addAction(plural(n, tr("Descartar cambios de 1 archivo…"), tr("Descartar cambios de %1 archivos…")),
                       this, [this, files] { discardFiles(files); });
        menu.addSeparator();
        menu.addAction(tr("Guardar parche…"), this, [this] { savePatch(false); });
    } else if (id == QLatin1String("untracked")) {
        menu.addAction(plural(n, tr("Preparar 1 archivo sin seguimiento"), tr("Preparar %1 archivos sin seguimiento")),
                       this, [this, files] { stageFiles(files, true); });
        menu.addAction(plural(n, tr("Borrar 1 archivo sin seguimiento…"), tr("Borrar %1 archivos sin seguimiento…")),
                       this, [this, files] { deleteFiles(files); });
    } else if (id == QLatin1String("staged")) {
        menu.addAction(plural(n, tr("Quitar 1 archivo de preparados"), tr("Quitar %1 archivos de preparados")),
                       this, [this, files] { stageFiles(files, false); });
        menu.addSeparator();
        menu.addAction(tr("Guardar parche…"), this, [this] { savePatch(true); });
    }
    menu.addSeparator();
    const bool collapsed = m_collapsedSections.contains(id);
    menu.addAction(collapsed ? tr("Desplegar") : tr("Plegar"), this, [this, id] { toggleSection(id); });
    menu.addAction(tr("Desplegar todo"), this, [this] { setAllSectionsCollapsed(false); });
    menu.addAction(tr("Plegar todo"), this, [this] { setAllSectionsCollapsed(true); });
    menu.addSeparator();
    QAction *group = menu.addAction(tr("Agrupar por carpeta"));
    group->setCheckable(true);
    group->setChecked(m_groupByFolder);
    connect(group, &QAction::toggled, this, &RepositoryView::setGroupByFolder);
    menu.exec(globalPos);
}

// Guarda en un archivo .patch el diff de los cambios sin preparar o preparados
// (git diff [--cached] --binary), listo para "git apply".
void RepositoryView::savePatch(bool staged)
{
    QStringList args{QStringLiteral("diff"), QStringLiteral("--binary")};
    if (staged)
        args << QStringLiteral("--cached");
    savePatchFromGit(args, QFileInfo(QDir::cleanPath(m_repo.workdir())).fileName()
                               + (staged ? QStringLiteral("-staged.patch") : QStringLiteral(".patch")));
}

void RepositoryView::savePatchFromGit(const QStringList &args, const QString &suggestedName)
{
    const QString suggested = QDir(m_repo.workdir()).absoluteFilePath(suggestedName);
    const QString path = QFileDialog::getSaveFileName(this, tr("Guardar parche"), suggested,
                                                      tr("Parches (*.patch *.diff);;Todos los archivos (*)"));
    if (path.isEmpty())
        return;
    QProcess git;
    git.setWorkingDirectory(m_repo.workdir());
    const QString program = gitExecutable();
    git.start(program.isEmpty() ? QStringLiteral("git") : program, args);
    const bool ran = git.waitForFinished(60000) && git.exitStatus() == QProcess::NormalExit && git.exitCode() == 0;
    QFile out(path);
    if (!ran || !out.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, tr("Guardar parche"),
                             tr("No se pudo guardar el parche.\n\n%1")
                                 .arg(ran ? out.errorString() : QString::fromLocal8Bit(git.readAllStandardError())));
        return;
    }
    out.write(git.readAllStandardOutput());
    Q_EMIT statusMessage(tr("Parche guardado en %1").arg(QDir::toNativeSeparators(path)));
}

// ---------------------------------------------------------------------------
// Menú contextual de la lista de commits
// ---------------------------------------------------------------------------
void RepositoryView::showWorkingMenu(const QPoint &globalPos)
{
    const GitRepository::Status st = m_repo.status();
    const bool busy = isBusy();
    QMenu menu(this);
    QAction *stage = menu.addAction(tr("Preparar todo (stage all)"));
    stage->setEnabled(!busy && !st.unstaged.isEmpty());
    connect(stage, &QAction::triggered, this, &RepositoryView::stageAllChanges);
    QAction *unstage = menu.addAction(tr("Quitar todo de preparados"));
    unstage->setEnabled(!busy && !st.staged.isEmpty());
    connect(unstage, &QAction::triggered, this, [this] {
        report(m_repo.unstageAll(), tr("quitar de preparados"));
        reload();
    });
    menu.addSeparator();
    QAction *discard = menu.addAction(tr("Descartar todos los cambios (discard all)…"));
    discard->setEnabled(!busy && !(st.staged.isEmpty() && st.unstaged.isEmpty()));
    connect(discard, &QAction::triggered, this, &RepositoryView::discardAllChanges);
    menu.exec(globalPos);
}

void RepositoryView::stageAllChanges()
{
    const bool ok = m_repo.stageAll();
    report(ok, tr("preparar"));
    if (ok)
        Q_EMIT statusMessage(tr("Todos los cambios preparados"));
    m_workingSelected = true;
    reload();
}

void RepositoryView::discardAllChanges()
{
    const GitRepository::Status st = m_repo.status();
    QStringList untracked, added;
    int tracked = 0;
    for (const auto &e : st.unstaged) {
        if (e.code == QLatin1Char('?'))
            untracked << e.path;
        else
            ++tracked;
    }
    for (const auto &e : st.staged)
        if (e.code == QLatin1Char('A'))
            added << e.path;   // no están en HEAD: el reset los borraría, mejor a la papelera
    tracked += int(st.staged.size() - added.size());

    QMessageBox box(QMessageBox::Warning, tr("Descartar todos los cambios"),
                    tr("¿Descartar todos los cambios, preparados y sin preparar?"), QMessageBox::Cancel, this);
    QStringList details;
    if (tracked > 0)
        details << tr("%1 cambio(s) en archivos con seguimiento vuelven a como están en HEAD.").arg(tracked);
    if (!added.isEmpty())
        details << tr("%1 archivo(s) nuevo(s) preparado(s) se mueven a la papelera.").arg(added.size());
    details << tr("Esta acción no se puede deshacer.");
    box.setInformativeText(details.join(QStringLiteral("\n\n")));
    QCheckBox *withUntracked = nullptr;
    if (!untracked.isEmpty()) {
        withUntracked = new QCheckBox(
            tr("Mover también a la papelera los %1 archivo(s) sin seguimiento").arg(untracked.size()), &box);
        box.setCheckBox(withUntracked);
    }
    QPushButton *discard = box.addButton(tr("Descartar todo"), QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != discard)
        return;

    QStringList toTrash = added;
    if (withUntracked && withUntracked->isChecked())
        toTrash << untracked;
    QStringList failed;
    for (const QString &path : std::as_const(toTrash))
        if (QFileInfo::exists(absolutePath(path)) && !QFile::moveToTrash(absolutePath(path)))
            failed << path;
    bool ok = true;
    if (m_repo.headCommitId().isEmpty())
        ok = m_repo.unstageAll();   // sin commits todavía: no hay HEAD al que volver
    else if (tracked > 0 || !added.isEmpty())
        ok = m_repo.discardAll();
    report(ok, tr("descartar"));
    if (!failed.isEmpty())
        QMessageBox::warning(this, tr("Descartar todos los cambios"),
                             tr("No se pudieron mover a la papelera:\n\n%1").arg(failed.join(QLatin1Char('\n'))));
    else if (ok)
        Q_EMIT statusMessage(tr("Cambios descartados"));
    m_workingSelected = true;
    reload();
}

void RepositoryView::showCommitMenu(const QPoint &pos)
{
    QListWidgetItem *item = m_commits->itemAt(pos);
    if (!item)
        return;
    if (item->data(KindRole).toInt() == 0) {
        m_commits->setCurrentItem(item);
        showWorkingMenu(m_commits->viewport()->mapToGlobal(pos));
        return;
    }
    if (item->data(KindRole).toInt() != 1)
        return;
    m_commits->setCurrentItem(item);
    const QString sha = item->data(IdRole).toString();
    const QString shortSha = sha.left(7);
    const GitRepository::CommitDetails d = m_repo.commitDetails(sha);
    const bool isMerge = d.parents.size() > 1;
    const bool detached = m_repo.isHeadDetached();
    const QString head = m_repo.headCommitId();
    const QString branch = m_repo.branchName();
    const bool inHead = m_repo.isAncestor(sha, head);
    const bool busy = isBusy();

    QMenu menu(this);
    auto add = [](QMenu *m, const QString &text, bool enabled, auto &&slot) {
        QAction *a = m->addAction(text);
        a->setEnabled(enabled);
        QObject::connect(a, &QAction::triggered, m, slot);
        return a;
    };
    auto withMainline = [isMerge](QStringList args, const QString &sha) {
        if (isMerge)
            args << QStringLiteral("-m") << QStringLiteral("1");
        return args << sha;
    };

    add(&menu, tr("Checkout del commit (HEAD desacoplado)…"), !busy && !(detached && sha == head),
        [this, sha] { checkoutCommit(sha); });
    add(&menu, tr("Revert %1").arg(shortSha), !busy, [this, sha, withMainline] {
        const QStringList args = withMainline({QStringLiteral("revert"), QStringLiteral("--no-edit")}, sha);
        runGit(args, QStringLiteral("git ") + args.join(QLatin1Char(' ')));
    });
    add(&menu, tr("Cherry-pick %1").arg(shortSha), !busy && !inHead, [this, sha, withMainline] {
        const QStringList args = withMainline({QStringLiteral("cherry-pick")}, sha);
        runGit(args, QStringLiteral("git ") + args.join(QLatin1Char(' ')));
    });
    add(&menu, tr("Copiar SHA"), true, [sha] { QApplication::clipboard()->setText(sha); });
    add(&menu, tr("Copiar mensaje"), true, [d] {
        QApplication::clipboard()->setText(d.body.isEmpty() ? d.summary : d.summary + QStringLiteral("\n\n") + d.body);
    });
    menu.addSeparator();

    QMenu *create = menu.addMenu(tr("Crear"));
    add(create, tr("Rama en este commit…"), !busy, [this, sha] { createBranchAt(sha); });
    add(create, tr("Etiqueta en este commit…"), !busy, [this, sha] { createTagAt(sha); });
    add(create, tr("Guardar parche…"), true, [this, sha] {
        savePatchFromGit({QStringLiteral("format-patch"), QStringLiteral("-1"), QStringLiteral("--binary"),
                          QStringLiteral("--stdout"), sha},
                         sha.left(10) + QStringLiteral(".patch"));
    });

    // Reescribir historial: solo commits de la rama actual sin merges hasta HEAD
    const QStringList chain = detached ? QStringList() : m_repo.firstParentChain(sha);
    const bool linear = !busy && !chain.isEmpty();
    const bool isRoot = d.parents.isEmpty();
    QMenu *edit = menu.addMenu(tr("Editar"));
    add(edit, tr("Editar mensaje del commit…"), linear, [this, sha] { editCommitMessage(sha); });
    add(edit, tr("Squash con el padre"), linear && !isRoot,
        [this, sha] { rewriteHistory(QStringLiteral("squash"), sha); });
    add(edit, tr("Mover arriba (más reciente)"), linear && sha != head,
        [this, sha] { rewriteHistory(QStringLiteral("up"), sha); });
    add(edit, tr("Mover abajo (más antiguo)"), linear && !isRoot,
        [this, sha] { rewriteHistory(QStringLiteral("down"), sha); });
    add(edit, tr("Eliminar commit…"), linear, [this, sha] { rewriteHistory(QStringLiteral("drop"), sha); });
    if (chain.isEmpty()) {
        edit->setToolTipsVisible(true);
        for (QAction *a : edit->actions())
            a->setToolTip(detached ? tr("No hay ninguna rama activa (HEAD desacoplado).")
                                   : tr("Solo commits de la rama actual, sin merges entre el commit y HEAD."));
    }

    QMenu *reset = menu.addMenu(detached ? tr("Reset de HEAD a este commit")
                                         : tr("Reset de «%1» a este commit").arg(branch));
    add(reset, tr("Soft (conserva los cambios preparados)"), !busy,
        [this, sha] { resetTo(sha, QStringLiteral("--soft")); });
    add(reset, tr("Mixed (conserva los cambios sin preparar)"), !busy,
        [this, sha] { resetTo(sha, QStringLiteral("--mixed")); });
    add(reset, tr("Hard (descarta los cambios)…"), !busy, [this, sha] { resetTo(sha, QStringLiteral("--hard")); });

    menu.exec(m_commits->viewport()->mapToGlobal(pos));
}

void RepositoryView::checkoutCommit(const QString &sha)
{
    const auto answer = QMessageBox::question(
        this, tr("Checkout del commit"),
        tr("¿Cambiar al commit %1?\n\nHEAD quedará desacoplado: los commits nuevos no pertenecerán a ninguna rama "
           "hasta que crees una.").arg(sha.left(7)));
    if (answer == QMessageBox::Yes)
        runGit({QStringLiteral("checkout"), QStringLiteral("--detach"), sha},
               QStringLiteral("git checkout --detach ") + sha.left(7));
}

void RepositoryView::createBranchAt(const QString &sha)
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Crear rama"),
                                               tr("Nombre de la nueva rama (se crea en el commit %1 y se cambia a ella):")
                                                   .arg(sha.left(7)),
                                               QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    const auto mode = askSubmoduleSwitch(name, tr("¿Crear la rama «%1» y cambiar a ella?").arg(name), false);
    if (mode)
        switchBranchWithGit({QStringLiteral("switch"), QStringLiteral("-c"), name, sha},
                            QStringLiteral("git switch -c %1 %2").arg(name, sha.left(7)), name, *mode);
}

void RepositoryView::createTagAt(const QString &sha)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Crear etiqueta"));
    auto *name = new QLineEdit(&dialog);
    auto *message = new QPlainTextEdit(&dialog);
    message->setPlaceholderText(tr("Opcional: con mensaje se crea una etiqueta anotada"));
    message->setTabChangesFocus(true);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(tr("Nombre de la etiqueta (en el commit %1):").arg(sha.left(7)), &dialog));
    layout->addWidget(name);
    layout->addWidget(new QLabel(tr("Mensaje"), &dialog));
    layout->addWidget(message, 1);
    layout->addWidget(buttons);
    dialog.resize(460, 260);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString tag = name->text().trimmed();
    const QString text = message->toPlainText().trimmed();
    if (tag.isEmpty())
        return;
    QStringList args{QStringLiteral("tag")};
    if (!text.isEmpty())
        args << QStringLiteral("-a") << QStringLiteral("-m") << text;
    args << tag << sha;
    runGit(args, QStringLiteral("git tag %1 %2").arg(tag, sha.left(7)));
}

void RepositoryView::resetTo(const QString &sha, const QString &mode)
{
    if (mode == QLatin1String("--hard")) {
        const auto answer = QMessageBox::warning(
            this, tr("Reset hard"),
            tr("«git reset --hard %1» descarta todos los cambios sin confirmar y los commits posteriores "
               "de la rama actual.\n\n¿Continuar?").arg(sha.left(7)),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes)
            return;
    }
    runGit({QStringLiteral("reset"), mode, sha}, QStringLiteral("git reset %1 %2").arg(mode, sha.left(7)));
}

void RepositoryView::editCommitMessage(const QString &sha)
{
    const GitRepository::CommitDetails d = m_repo.commitDetails(sha);
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Editar mensaje del commit %1").arg(sha.left(7)));
    auto *text = new QPlainTextEdit(&dialog);
    text->setFont(Theme::editorFont());
    const QString original = d.body.isEmpty() ? d.summary : d.summary + QStringLiteral("\n\n") + d.body;
    text->setPlainText(original);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(text, 1);
    layout->addWidget(buttons);
    dialog.resize(620, 300);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString message = text->toPlainText().trimmed();
    if (message.isEmpty() || message == original.trimmed())
        return;
    rewriteHistory(QStringLiteral("reword"), sha, message);
}

// Reescribe el historial con "git rebase -i" sin intervención: BatCode hace de editor
// de la lista de tareas (y del mensaje, en reword) a través de RebaseHelper.
void RepositoryView::rewriteHistory(const QString &op, const QString &sha, const QString &message)
{
    if (isBusy()) {
        QMessageBox::information(this, tr("Git"), tr("Espera a que termine «%1».").arg(m_runningTitle));
        return;
    }
    const QString upstream = m_repo.upstreamCommitId();
    if (!upstream.isEmpty() && m_repo.isAncestor(sha, upstream)) {
        const auto answer = QMessageBox::warning(
            this, tr("Reescribir historial"),
            tr("El commit %1 ya está en «%2».\n\nDespués tendrás que hacer un push forzado y quien ya lo haya "
               "descargado tendrá que reajustar su rama. ¿Continuar?").arg(sha.left(7), m_repo.upstreamName()),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes)
            return;
    } else if (op == QLatin1String("drop")) {
        const auto answer = QMessageBox::question(this, tr("Eliminar commit"),
                                                  tr("¿Eliminar el commit %1 de la rama «%2»?")
                                                      .arg(sha.left(7), m_repo.branchName()));
        if (answer != QMessageBox::Yes)
            return;
    }

    // Base del rebase: el padre (o el abuelo si la operación involucra al padre)
    const bool needsParent = op == QLatin1String("squash") || op == QLatin1String("down");
    QString base = m_repo.commitDetails(sha).parents.value(0);
    if (needsParent && !base.isEmpty())
        base = m_repo.commitDetails(base).parents.value(0);

    QHash<QString, QString> env;
    env.insert(QStringLiteral("GIT_SEQUENCE_EDITOR"),
               RebaseHelper::editorCommand({QStringLiteral("--rebase-todo"), op, sha}));
    QString messageFile;
    if (op == QLatin1String("reword")) {
        messageFile = QDir(QDir::tempPath()).absoluteFilePath(
            QStringLiteral("batcode-reword-%1-%2.txt").arg(QCoreApplication::applicationPid()).arg(m_runCounter + 1));
        QFile f(messageFile);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QMessageBox::warning(this, tr("Git"), tr("No se pudo crear un archivo temporal.\n\n%1").arg(f.errorString()));
            return;
        }
        f.write(message.toUtf8() + '\n');
        f.close();
        env.insert(QStringLiteral("GIT_EDITOR"),
                   RebaseHelper::editorCommand({QStringLiteral("--rebase-message"), messageFile}));
        connect(this, &RepositoryView::commandFinished, this, [messageFile] { QFile::remove(messageFile); },
                Qt::SingleShotConnection);
    }

    QStringList args{QStringLiteral("rebase"), QStringLiteral("-i"), QStringLiteral("--autostash")};
    if (base.isEmpty())
        args << QStringLiteral("--root");
    else
        args << base;

    QString title;
    if (op == QLatin1String("reword"))
        title = tr("Editar mensaje de %1");
    else if (op == QLatin1String("squash"))
        title = tr("Squash de %1 con su padre");
    else if (op == QLatin1String("up"))
        title = tr("Mover %1 arriba");
    else if (op == QLatin1String("down"))
        title = tr("Mover %1 abajo");
    else
        title = tr("Eliminar %1");
    runGit(args, title.arg(sha.left(7)), env);
}

// ---------------------------------------------------------------------------
// Pestaña Archivos agrupada por carpetas
// ---------------------------------------------------------------------------
// Reordena las filas ya creadas: dentro de cada sección, una fila por carpeta
// (las cadenas de carpetas con una sola subcarpeta se compactan: "src/app") y
// debajo, sangrados, sus archivos con solo el nombre. Las filas de archivo
// conservan sus datos, así que la selección y los menús siguen funcionando.
namespace {
struct FolderNode {
    QMap<QString, FolderNode *> dirs;   // ordenadas por nombre
    QList<QListWidgetItem *> files;
    ~FolderNode() { qDeleteAll(dirs); }
};

QString folderKey(const QString &section, const QString &folder)
{
    return section + QLatin1Char('|') + folder;
}
} // namespace

void RepositoryView::groupFileList()
{
    if (!m_groupByFolder || m_files->count() == 0)
        return;
    // Selección actual (las filas se sacan y se vuelven a meter)
    QSet<QListWidgetItem *> selected;
    for (QListWidgetItem *item : m_files->selectedItems())
        selected.insert(item);

    struct Block {
        QListWidgetItem *header = nullptr;
        QList<QListWidgetItem *> files;
    };
    QList<Block> blocks;
    while (m_files->count() > 0) {
        QListWidgetItem *item = m_files->takeItem(0);
        if (item->data(FilePathRole).toString().isEmpty()) {
            blocks.append(Block{item, {}});
        } else {
            if (blocks.isEmpty())
                blocks.append(Block{});
            blocks.last().files.append(item);
        }
    }

    const Theme::Colors &c = Theme::colors();
    for (const Block &block : std::as_const(blocks)) {
        if (block.header)
            m_files->addItem(block.header);
        if (block.files.isEmpty())
            continue;
        const QString section = block.files.first()->data(SectionRole).toString();
        FolderNode root;
        for (QListWidgetItem *item : block.files) {
            const QStringList parts = item->data(FilePathRole).toString().split(QLatin1Char('/'), Qt::SkipEmptyParts);
            FolderNode *node = &root;
            for (int i = 0; i + 1 < parts.size(); ++i) {
                FolderNode *&child = node->dirs[parts.at(i)];
                if (!child)
                    child = new FolderNode;
                node = child;
            }
            node->files.append(item);
        }
        // Recorrido: carpetas primero (compactadas), luego los archivos de ese nivel
        std::function<void(FolderNode *, const QString &, int)> addRows = [&](FolderNode *node, const QString &prefix,
                                                                              int depth) {
            const QString indent(depth * 4, QLatin1Char(' '));
            for (auto it = node->dirs.cbegin(); it != node->dirs.cend(); ++it) {
                QString label = it.key();
                FolderNode *dir = it.value();
                while (dir->files.isEmpty() && dir->dirs.size() == 1) {
                    label += QLatin1Char('/') + dir->dirs.firstKey();
                    dir = dir->dirs.first();
                }
                const QString path = prefix.isEmpty() ? label : prefix + QLatin1Char('/') + label;
                const bool collapsed = m_collapsedFolders.contains(folderKey(section, path));
                const QString arrow(collapsed ? QChar(0x25B8) : QChar(0x25BE));
                auto *row = new QListWidgetItem(QStringLiteral("%1%2  %3/").arg(indent, arrow, label));
                row->setFlags(Qt::ItemIsEnabled);   // no seleccionable: clic = plegar, clic derecho = sus archivos
                row->setData(KindRole, QStringLiteral("folder"));
                row->setData(SectionRole, section);
                row->setData(IdRole, path);   // carpeta (ruta relativa)
                row->setForeground(c.muted);
                row->setToolTip(path + QLatin1Char('/'));
                m_files->addItem(row);
                addRows(dir, path, depth + 1);
            }
            for (QListWidgetItem *item : std::as_const(node->files)) {
                const QString code = item->data(CodeRole).toString();
                const QString name = item->data(FilePathRole).toString().section(QLatin1Char('/'), -1);
                const QString shownCode = code == QLatin1String("?") ? QStringLiteral("U") : code;
                item->setText(QStringLiteral("%1%2   %3").arg(indent, shownCode, name));
                if (!item->toolTip().contains(item->data(FilePathRole).toString()))
                    item->setToolTip(item->data(FilePathRole).toString() + QStringLiteral("\n") + item->toolTip());
                m_files->addItem(item);
            }
        };
        addRows(&root, QString(), 0);
    }
    for (QListWidgetItem *item : std::as_const(selected))
        if (m_files->row(item) >= 0)
            item->setSelected(true);
    applyFolderCollapse();
}

// Oculta lo que hay dentro de las carpetas plegadas. Solo cuentan las carpetas que tienen fila
// ahora mismo: al cambiar los archivos, las carpetas se compactan de otra forma ("Content" pasa a
// ser "Content/Sounds/Combat") y una carpeta plegada que ya no existe escondía todo sin dejar
// ninguna fila para volver a desplegarlo.
void RepositoryView::applyFolderCollapse()
{
    QStringList activeKeys;
    for (int i = 0; i < m_files->count(); ++i) {
        QListWidgetItem *item = m_files->item(i);
        if (item->data(KindRole).toString() != QLatin1String("folder"))
            continue;
        const QString key = folderKey(item->data(SectionRole).toString(), item->data(IdRole).toString());
        if (m_collapsedFolders.contains(key))
            activeKeys << key;
    }
    for (int i = 0; i < m_files->count(); ++i) {
        QListWidgetItem *item = m_files->item(i);
        const bool isFolder = item->data(KindRole).toString() == QLatin1String("folder");
        const QString path = isFolder ? item->data(IdRole).toString() : item->data(FilePathRole).toString();
        if (path.isEmpty()) {
            item->setHidden(false);
            continue;
        }
        const QString section = item->data(SectionRole).toString();
        bool hidden = false;
        for (const QString &key : std::as_const(activeKeys)) {
            const QString prefix = section + QLatin1Char('|');
            if (!key.startsWith(prefix))
                continue;
            const QString folder = key.mid(prefix.size());
            if (path.startsWith(folder + QLatin1Char('/')) && path != folder) {
                hidden = true;
                break;
            }
        }
        item->setHidden(hidden);
    }
}

void RepositoryView::toggleFolder(QListWidgetItem *folderRow)
{
    const QString folder = folderRow->data(IdRole).toString();
    const QString key = folderKey(folderRow->data(SectionRole).toString(), folder);
    const bool collapse = !m_collapsedFolders.contains(key);
    if (collapse)
        m_collapsedFolders.insert(key);
    else
        m_collapsedFolders.remove(key);
    QString text = folderRow->text();
    const int arrow = text.indexOf(collapse ? QChar(0x25BE) : QChar(0x25B8));
    if (arrow >= 0)
        text[arrow] = collapse ? QChar(0x25B8) : QChar(0x25BE);
    folderRow->setText(text);
    applyFolderCollapse();
}

// Clic derecho en una carpeta: se seleccionan todos sus archivos de esa sección
// y se abre el menú de archivos (Stage, Unstage, Descartar, …) para todos ellos
void RepositoryView::showFolderMenu(QListWidgetItem *folderRow, const QPoint &globalPos)
{
    const QString folder = folderRow->data(IdRole).toString();
    const QString section = folderRow->data(SectionRole).toString();
    m_files->clearSelection();
    int count = 0;
    for (int i = 0; i < m_files->count(); ++i) {
        QListWidgetItem *item = m_files->item(i);
        if (item->data(SectionRole).toString() == section
            && item->data(FilePathRole).toString().startsWith(folder + QLatin1Char('/'))) {
            item->setSelected(true);
            ++count;
        }
    }
    if (count > 0)
        showFileMenu(globalPos);
}

void RepositoryView::setGroupByFolder(bool group)
{
    if (group == m_groupByFolder)
        return;
    m_groupByFolder = group;
    QSettings().setValue(QStringLiteral("git/groupFilesByFolder"), group);
    showSelection();   // vuelve a construir la lista
}
