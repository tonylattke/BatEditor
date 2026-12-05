#include "PdfViewer.h"

#include "Theme.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPdfDocument>
#include <QPdfLink>
#include <QPdfPageNavigator>
#include <QPdfSearchModel>
#include <QPdfSelection>
#include <QPdfView>
#include <QScrollBar>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>

#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
#define BATCODE_PDF_SEARCH 1
#endif

namespace {
constexpr int kFitWidth = -1;
constexpr int kFitPage = -2;
}

PdfViewer::PdfViewer(QWidget *parent)
    : FileViewer(parent)
    , m_document(new QPdfDocument(this))
    , m_view(new QPdfView(this))
{
    const Theme::Colors &c = Theme::colors();
    m_view->setDocument(m_document);
    m_view->setPageMode(QPdfView::PageMode::MultiPage);
    m_view->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    m_view->setPageSpacing(12);
    m_view->setFrameShape(QFrame::NoFrame);
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    m_view->viewport()->installEventFilter(this);
    QPalette p = m_view->palette();
    p.setColor(QPalette::Dark, c.backgroundAlt);
    p.setColor(QPalette::Window, c.backgroundAlt);
    p.setColor(QPalette::Base, c.backgroundAlt);
    m_view->setPalette(p);
    setFocusProxy(m_view);

    auto *toolbar = new QWidget(this);
    toolbar->setObjectName(QStringLiteral("viewerToolbar"));
    toolbar->setAttribute(Qt::WA_StyledBackground);
    toolbar->setStyleSheet(toolbarStyle());
    auto *bar = new QHBoxLayout(toolbar);
    bar->setContentsMargins(8, 4, 8, 4);
    bar->setSpacing(4);
    auto button = [toolbar, bar](const QString &text, const QString &tip) {
        auto *b = new QToolButton(toolbar);
        b->setText(text);
        b->setToolTip(tip);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::NoFocus);
        bar->addWidget(b);
        return b;
    };
    m_prevButton = button(QStringLiteral("◀"), tr("Página anterior"));
    m_page = new QSpinBox(toolbar);
    m_page->setRange(1, 1);
    m_page->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_page->setAlignment(Qt::AlignCenter);
    m_page->setKeyboardTracking(false);
    m_page->setMinimumWidth(m_page->fontMetrics().horizontalAdvance(QStringLiteral("00000")) + 12);
    bar->addWidget(m_page);
    m_pageCount = new QLabel(toolbar);
    bar->addWidget(m_pageCount);
    m_nextButton = button(QStringLiteral("▶"), tr("Página siguiente"));
    bar->addSpacing(12);
    auto *zoomOut = button(QStringLiteral("−"), tr("Alejar (Ctrl+rueda)"));
    m_zoom = new QComboBox(toolbar);
    m_zoom->setFocusPolicy(Qt::NoFocus);
    m_zoom->addItem(tr("Ajustar al ancho"), kFitWidth);
    m_zoom->addItem(tr("Página completa"), kFitPage);
    for (int percent : {50, 75, 100, 125, 150, 200, 300, 400})
        m_zoom->addItem(QStringLiteral("%1 %").arg(percent), percent);
    bar->addWidget(m_zoom);
    auto *zoomIn = button(QStringLiteral("+"), tr("Acercar (Ctrl+rueda)"));
    bar->addStretch(1);
    m_searchEdit = new QLineEdit(toolbar);
    m_searchEdit->setPlaceholderText(tr("Buscar en el PDF (Ctrl+F)"));
    m_searchEdit->setClearButtonEnabled(true);
    m_searchEdit->setMinimumWidth(200);
    m_searchEdit->installEventFilter(this);
    bar->addWidget(m_searchEdit);
    auto *searchPrev = button(QStringLiteral("↑"), tr("Resultado anterior (Shift+Enter)"));
    auto *searchNextButton = button(QStringLiteral("↓"), tr("Resultado siguiente (Enter)"));
    m_searchCount = new QLabel(toolbar);
    bar->addWidget(m_searchCount);
    bar->addSpacing(8);
    auto *copy = button(tr("Copiar texto"), tr("Copiar el texto de la página actual"));

    m_message = new QLabel(this);
    m_message->setAlignment(Qt::AlignCenter);
    m_message->setWordWrap(true);
    m_message->setStyleSheet(QStringLiteral("color: %1; padding: 30px;").arg(c.muted.name()));
    m_message->hide();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(toolbar);
    layout->addWidget(m_view, 1);
    layout->addWidget(m_message, 1);

    m_searchTimer = new QTimer(this);
    m_searchTimer->setSingleShot(true);
    m_searchTimer->setInterval(250);

    connect(m_prevButton, &QToolButton::clicked, this,
            [this] { goToPage(m_view->pageNavigator()->currentPage() - 1); });
    connect(m_nextButton, &QToolButton::clicked, this,
            [this] { goToPage(m_view->pageNavigator()->currentPage() + 1); });
    connect(m_page, &QSpinBox::valueChanged, this, [this](int value) { goToPage(value - 1); });
    connect(m_view->pageNavigator(), &QPdfPageNavigator::currentPageChanged, this, [this] { updatePageControls(); });
    connect(m_zoom, &QComboBox::activated, this, &PdfViewer::applyZoomChoice);
    connect(zoomIn, &QToolButton::clicked, this, [this] { setCustomZoom(m_view->zoomFactor() * 1.25); });
    connect(zoomOut, &QToolButton::clicked, this, [this] { setCustomZoom(m_view->zoomFactor() / 1.25); });
    connect(copy, &QToolButton::clicked, this, [this] { copyText(false); });
    connect(m_view, &QWidget::customContextMenuRequested, this,
            [this](const QPoint &pos) { showContextMenu(m_view->viewport()->mapToGlobal(pos)); });

#ifdef BATCODE_PDF_SEARCH
    m_search = new QPdfSearchModel(this);
    m_search->setDocument(m_document);
    m_view->setSearchModel(m_search);
    connect(m_searchEdit, &QLineEdit::textChanged, m_searchTimer, qOverload<>(&QTimer::start));
    connect(m_searchTimer, &QTimer::timeout, this, [this] {
        m_searchIndex = -1;
        m_search->setSearchString(m_searchEdit->text());
        updateSearchCount();
    });
    connect(m_search, &QAbstractItemModel::rowsInserted, this, &PdfViewer::updateSearchCount);
    connect(m_search, &QAbstractItemModel::modelReset, this, &PdfViewer::updateSearchCount);
    connect(m_searchEdit, &QLineEdit::returnPressed, this, [this] { searchNext(false); });
    connect(searchPrev, &QToolButton::clicked, this, [this] { searchNext(true); });
    connect(searchNextButton, &QToolButton::clicked, this, [this] { searchNext(false); });
#else
    // Qt < 6.6: QPdfView no sabe resaltar resultados
    m_searchEdit->hide();
    searchPrev->hide();
    searchNextButton->hide();
    m_searchCount->hide();
#endif
    updatePageControls();
}

bool PdfViewer::load(const QString &path, QString *error)
{
    const bool reload = path == m_path && m_document->pageCount() > 0;
    const int page = reload ? m_view->pageNavigator()->currentPage() : 0;
    m_path = path;
    m_document->close();
    m_document->setPassword(QString());
    QPdfDocument::Error result = m_document->load(path);
    // Protegido con contraseña: se pide hasta acertar o cancelar
    while (result == QPdfDocument::Error::IncorrectPassword) {
        bool ok = false;
        const QString password = QInputDialog::getText(
            this, tr("PDF protegido"), tr("Contraseña de %1:").arg(QFileInfo(path).fileName()), QLineEdit::Password,
            QString(), &ok);
        if (!ok)
            break;
        m_document->setPassword(password);
        result = m_document->load(path);
    }

    QString message;
    switch (result) {
    case QPdfDocument::Error::None: break;
    case QPdfDocument::Error::FileNotFound: message = tr("No se encontró el archivo."); break;
    case QPdfDocument::Error::InvalidFileFormat: message = tr("El archivo no es un PDF válido o está dañado."); break;
    case QPdfDocument::Error::IncorrectPassword: message = tr("El PDF está protegido con contraseña."); break;
    case QPdfDocument::Error::UnsupportedSecurityScheme: message = tr("El PDF usa un cifrado no soportado."); break;
    default: message = tr("No se pudo abrir el PDF."); break;
    }
    m_view->setVisible(message.isEmpty());
    m_message->setVisible(!message.isEmpty());
    m_message->setText(message);
    if (!message.isEmpty() && error)
        *error = message;

    if (message.isEmpty() && reload && page > 0)
        QTimer::singleShot(0, this, [this, page] { goToPage(page); });
#ifdef BATCODE_PDF_SEARCH
    if (!m_searchEdit->text().isEmpty())
        m_searchTimer->start();
#endif
    updatePageControls();
    updateSummary();
    return message.isEmpty();
}

bool PdfViewer::focusFind()
{
#ifdef BATCODE_PDF_SEARCH
    m_searchEdit->setFocus();
    m_searchEdit->selectAll();
    return true;
#else
    return false;
#endif
}

void PdfViewer::goToPage(int page)
{
    const int count = m_document->pageCount();
    if (count <= 0)
        return;
    page = qBound(0, page, count - 1);
    QPdfPageNavigator *nav = m_view->pageNavigator();
    if (page != nav->currentPage())
        nav->jump(page, QPointF(), nav->currentZoom());
    updatePageControls();
}

void PdfViewer::applyZoomChoice(int index)
{
    const int value = m_zoom->itemData(index).toInt();
    if (value == kFitWidth) {
        m_view->setZoomMode(QPdfView::ZoomMode::FitToWidth);
    } else if (value == kFitPage) {
        m_view->setZoomMode(QPdfView::ZoomMode::FitInView);
    } else {
        m_view->setZoomMode(QPdfView::ZoomMode::Custom);
        m_view->setZoomFactor(value / 100.0);
    }
}

void PdfViewer::setCustomZoom(qreal factor)
{
    // Desde "ajustar", se parte del zoom que se está viendo
    if (m_view->zoomMode() != QPdfView::ZoomMode::Custom && m_document->pageCount() > 0) {
        const QSizeF page = m_document->pagePointSize(m_view->pageNavigator()->currentPage());
        const qreal dpi = logicalDpiX() / 72.0;
        if (page.width() > 0 && page.height() > 0) {
            const qreal widthFactor = (m_view->viewport()->width() - 12) / (page.width() * dpi);
            const qreal heightFactor = (m_view->viewport()->height() - 12) / (page.height() * dpi);
            const qreal current = m_view->zoomMode() == QPdfView::ZoomMode::FitToWidth
                ? widthFactor
                : qMin(widthFactor, heightFactor);
            factor = factor / m_view->zoomFactor() * current;
        }
    }
    factor = qBound(0.1, factor, 8.0);
    m_view->setZoomMode(QPdfView::ZoomMode::Custom);
    m_view->setZoomFactor(factor);
    m_zoom->setEditable(false);
    const int percent = qRound(factor * 100);
    int index = m_zoom->findData(percent);
    if (index < 0) {
        // Valor intermedio: se muestra en una entrada temporal al final
        const int last = m_zoom->count() - 1;
        if (m_zoom->itemData(last).toInt() > 400 || m_zoom->itemData(last).toInt() == 0)
            m_zoom->removeItem(last);
        m_zoom->addItem(QStringLiteral("%1 %").arg(percent), 0);
        index = m_zoom->count() - 1;
    }
    m_zoom->setCurrentIndex(index);
}

void PdfViewer::updatePageControls()
{
    const int count = m_document->pageCount();
    const int current = m_view->pageNavigator()->currentPage();
    const QSignalBlocker block(m_page);
    m_page->setRange(1, qMax(1, count));
    m_page->setValue(current + 1);
    m_page->setEnabled(count > 0);
    m_pageCount->setText(QStringLiteral("/ %1").arg(count));
    m_prevButton->setEnabled(current > 0);
    m_nextButton->setEnabled(current + 1 < count);
}

void PdfViewer::updateSummary()
{
    QStringList parts{QStringLiteral("PDF")};
    const int count = m_document->pageCount();
    if (count > 0)
        parts << (count == 1 ? tr("1 página") : tr("%1 páginas").arg(count));
    const QString title = m_document->metaData(QPdfDocument::MetaDataField::Title).toString().trimmed();
    if (!title.isEmpty())
        parts << title;
    if (!m_path.isEmpty())
        parts << formatFileSize(QFileInfo(m_path).size());
    setSummary(parts.join(QStringLiteral(" · ")));
}

void PdfViewer::copyText(bool wholeDocument)
{
    const int count = m_document->pageCount();
    if (count <= 0)
        return;
    QStringList pages;
    if (wholeDocument) {
        for (int i = 0; i < count; ++i)
            pages << m_document->getAllText(i).text();
    } else {
        pages << m_document->getAllText(m_view->pageNavigator()->currentPage()).text();
    }
    QApplication::clipboard()->setText(pages.join(QStringLiteral("\n\n")));
}

void PdfViewer::showContextMenu(const QPoint &globalPos)
{
    QMenu menu(this);
    const bool hasPages = m_document->pageCount() > 0;
    menu.addAction(tr("Copiar el texto de esta página"), this, [this] { copyText(false); })->setEnabled(hasPages);
    menu.addAction(tr("Copiar todo el texto del documento"), this, [this] { copyText(true); })->setEnabled(hasPages);
    menu.addSeparator();
    menu.addAction(tr("Ajustar al ancho"), this, [this] {
        m_zoom->setCurrentIndex(0);
        applyZoomChoice(0);
    });
    menu.addAction(tr("Página completa"), this, [this] {
        m_zoom->setCurrentIndex(1);
        applyZoomChoice(1);
    });
    menu.exec(globalPos);
}

void PdfViewer::searchNext(bool backwards)
{
#ifdef BATCODE_PDF_SEARCH
    const int count = m_search->rowCount(QModelIndex());
    if (count <= 0)
        return;
    m_searchIndex = m_searchIndex < 0 ? (backwards ? count - 1 : 0)
                                      : (m_searchIndex + (backwards ? -1 : 1) + count) % count;
    m_view->setCurrentSearchResultIndex(m_searchIndex);
    m_view->pageNavigator()->jump(m_search->resultAtIndex(m_searchIndex));
    updateSearchCount();
#else
    Q_UNUSED(backwards);
#endif
}

void PdfViewer::updateSearchCount()
{
#ifdef BATCODE_PDF_SEARCH
    const int count = m_search->rowCount(QModelIndex());
    if (m_searchEdit->text().isEmpty())
        m_searchCount->clear();
    else if (count == 0)
        m_searchCount->setText(tr("Sin resultados"));
    else if (m_searchIndex >= 0)
        m_searchCount->setText(QStringLiteral("%1 / %2").arg(m_searchIndex + 1).arg(count));
    else
        m_searchCount->setText(count == 1 ? tr("1 resultado") : tr("%1 resultados").arg(count));
#endif
}

bool PdfViewer::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_view->viewport() && event->type() == QEvent::Wheel) {
        auto *wheel = static_cast<QWheelEvent *>(event);
        if (wheel->modifiers() & Qt::ControlModifier) {
            const double steps = wheel->angleDelta().y() / 120.0;
            if (steps != 0.0)
                setCustomZoom(m_view->zoomFactor() * std::pow(1.15, steps));
            return true;
        }
    }
    if (watched == m_searchEdit && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) && (key->modifiers() & Qt::ShiftModifier)) {
            searchNext(true);
            return true;
        }
        if (key->key() == Qt::Key_Escape) {
            m_view->setFocus();
            return true;
        }
    }
    return FileViewer::eventFilter(watched, event);
}

void PdfViewer::keyPressEvent(QKeyEvent *event)
{
    if (event->matches(QKeySequence::Copy)) {
        copyText(false);
        return;
    }
    FileViewer::keyPressEvent(event);
}
