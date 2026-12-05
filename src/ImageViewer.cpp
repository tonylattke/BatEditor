#include "ImageViewer.h"

#include "ImageDecoders.h"
#include "Theme.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QMovie>
#include <QPainter>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#ifdef BATCODE_HAS_SVG
#include <QSvgRenderer>
#endif

#include <cmath>
#include <cstring>
#include <functional>
#include <memory>

// ---------------------------------------------------------------------------
// Lienzo: dibuja la imagen con zoom y desplazamiento
// ---------------------------------------------------------------------------
class ImageCanvas : public QWidget
{
public:
    explicit ImageCanvas(QWidget *parent) : QWidget(parent)
    {
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setMinimumSize(80, 80);
        // Fondo de cuadros para ver la transparencia
        QPixmap checker(16, 16);
        checker.fill(QColor(0x3a, 0x3d, 0x45));
        QPainter p(&checker);
        p.fillRect(0, 0, 8, 8, QColor(0x2c, 0x2f, 0x36));
        p.fillRect(8, 8, 8, 8, QColor(0x2c, 0x2f, 0x36));
        m_checker = QBrush(checker);
    }

    std::function<void()> onZoomChanged;
    std::function<void(const QPoint &)> onHover;   // (-1, -1) fuera de la imagen

    void setImage(const QImage &image, bool resetView)
    {
#ifdef BATCODE_HAS_SVG
        m_svg.reset();
#endif
        m_message.clear();
        m_image = image;
        m_pixmap = QPixmap::fromImage(image);
        m_size = image.size();
        m_scaled = QPixmap();
        if (resetView || m_size.isEmpty())
            fitToWindow();
        else
            update();
    }

#ifdef BATCODE_HAS_SVG
    void setSvg(std::unique_ptr<QSvgRenderer> svg)
    {
        m_message.clear();
        m_image = QImage();
        m_pixmap = QPixmap();
        m_scaled = QPixmap();
        m_svg = std::move(svg);
        m_size = m_svg->defaultSize();
        if (m_size.isEmpty())
            m_size = m_svg->viewBox().size().isEmpty() ? QSize(512, 512) : m_svg->viewBox().size();
        QObject::connect(m_svg.get(), &QSvgRenderer::repaintNeeded, this, [this] { update(); });
        fitToWindow();
    }
#endif

    void showMessage(const QString &message)
    {
#ifdef BATCODE_HAS_SVG
        m_svg.reset();
#endif
        m_image = QImage();
        m_pixmap = QPixmap();
        m_scaled = QPixmap();
        m_size = QSize();
        m_message = message;
        update();
    }

    const QImage &image() const { return m_image; }
    QSize sourceSize() const { return m_size; }
    double zoom() const { return m_zoom; }
    bool isFit() const { return m_fit; }

    void fitToWindow()
    {
        m_fit = true;
        if (!m_size.isEmpty() && width() > 0 && height() > 0) {
            const double zx = double(width() - 20) / m_size.width();
            const double zy = double(height() - 20) / m_size.height();
            m_zoom = qBound(0.005, qMin(1.0, qMin(zx, zy)), 64.0);   // las pequeñas, a su tamaño
        } else {
            m_zoom = 1.0;
        }
        centerImage();
        m_scaled = QPixmap();
        update();
        if (onZoomChanged)
            onZoomChanged();
    }

    void setZoom(double zoom, const QPointF &anchor)
    {
        zoom = qBound(0.005, zoom, 64.0);
        if (m_size.isEmpty() || qFuzzyCompare(zoom, m_zoom))
            return;
        // El punto bajo el cursor se queda quieto
        m_offset = anchor - (anchor - m_offset) * (zoom / m_zoom);
        m_zoom = zoom;
        m_fit = false;
        m_scaled = QPixmap();
        clampOffset();
        update();
        if (onZoomChanged)
            onZoomChanged();
    }

    void zoomBy(double factor) { setZoom(m_zoom * factor, QPointF(width() / 2.0, height() / 2.0)); }
    void actualSize(const QPointF &anchor) { setZoom(1.0, anchor); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const Theme::Colors &c = Theme::colors();
        QPainter p(this);
        p.fillRect(rect(), c.backgroundAlt);
        if (!m_message.isEmpty()) {
            p.setPen(c.muted);
            p.drawText(rect().adjusted(30, 30, -30, -30), Qt::AlignCenter | Qt::TextWordWrap, m_message);
            return;
        }
        if (m_size.isEmpty())
            return;
        const QRectF target(m_offset, QSizeF(m_size) * m_zoom);
        const QRectF visible = target.intersected(QRectF(rect()));
        if (visible.isEmpty())
            return;
        p.save();
        p.setBrushOrigin(target.topLeft());
        p.fillRect(visible, m_checker);
        p.restore();

#ifdef BATCODE_HAS_SVG
        if (m_svg) {
            p.setRenderHint(QPainter::Antialiasing);
            m_svg->render(&p, target);
            drawBorder(p, target);
            return;
        }
#endif
        if (m_zoom < 1.0) {
            // Reducida: copia escalada con suavizado, rehecha solo al cambiar el zoom
            const qreal dpr = devicePixelRatioF();
            const QSize scaledSize((target.size() * dpr).toSize());
            if (m_scaled.isNull() || m_scaled.size() != scaledSize) {
                m_scaled = QPixmap::fromImage(
                    m_image.scaled(scaledSize.expandedTo(QSize(1, 1)), Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
                m_scaled.setDevicePixelRatio(dpr);
            }
            p.drawPixmap(target.topLeft(), m_scaled);
        } else {
            // Ampliada: solo la parte visible; píxeles nítidos a partir de 2×
            p.setRenderHint(QPainter::SmoothPixmapTransform, m_zoom < 2.0);
            const QRectF source((visible.topLeft() - m_offset) / m_zoom, visible.size() / m_zoom);
            p.drawPixmap(visible, m_pixmap, source);
            if (m_zoom >= 16.0)
                drawPixelGrid(p, visible);
        }
        drawBorder(p, target);
    }

    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        if (m_fit)
            fitToWindow();
        else
            clampOffset();
    }

    void wheelEvent(QWheelEvent *event) override
    {
        const double steps = event->angleDelta().y() / 120.0;
        if (steps != 0.0)
            setZoom(m_zoom * std::pow(1.2, steps), event->position());
        event->accept();
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        setFocus();
        if (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton) {
            m_dragging = true;
            m_lastMouse = event->position();
            setCursor(Qt::ClosedHandCursor);
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (m_dragging) {
            m_offset += event->position() - m_lastMouse;
            m_lastMouse = event->position();
            m_fit = false;
            clampOffset();
            update();
        }
        if (onHover) {
            const QPointF p = (event->position() - m_offset) / m_zoom;
            const QPoint pixel(int(std::floor(p.x())), int(std::floor(p.y())));
            onHover(QRect(QPoint(0, 0), m_size).contains(pixel) ? pixel : QPoint(-1, -1));
        }
    }

    void mouseReleaseEvent(QMouseEvent *) override
    {
        m_dragging = false;
        unsetCursor();
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        // Alterna entre ajustar a la ventana y el tamaño real en ese punto
        if (event->button() != Qt::LeftButton)
            return;
        if (m_fit && !qFuzzyCompare(m_zoom, 1.0))
            actualSize(event->position());
        else
            fitToWindow();
    }

    void leaveEvent(QEvent *) override
    {
        if (onHover)
            onHover(QPoint(-1, -1));
    }

private:
    void centerImage()
    {
        const QSizeF scaled = QSizeF(m_size) * m_zoom;
        m_offset = QPointF((width() - scaled.width()) / 2.0, (height() - scaled.height()) / 2.0);
    }

    // Si la imagen cabe, centrada; si no, sin dejar hueco en los bordes
    void clampOffset()
    {
        const QSizeF scaled = QSizeF(m_size) * m_zoom;
        if (scaled.width() <= width())
            m_offset.setX((width() - scaled.width()) / 2.0);
        else
            m_offset.setX(qBound(width() - scaled.width(), m_offset.x(), 0.0));
        if (scaled.height() <= height())
            m_offset.setY((height() - scaled.height()) / 2.0);
        else
            m_offset.setY(qBound(height() - scaled.height(), m_offset.y(), 0.0));
    }

    void drawBorder(QPainter &p, const QRectF &target)
    {
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(QPen(Theme::colors().border, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRect(target.adjusted(-0.5, -0.5, 0.5, 0.5));
    }

    void drawPixelGrid(QPainter &p, const QRectF &visible)
    {
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(QPen(QColor(0, 0, 0, 60), 1));
        const double firstX = std::ceil((visible.left() - m_offset.x()) / m_zoom);
        const double firstY = std::ceil((visible.top() - m_offset.y()) / m_zoom);
        for (double x = m_offset.x() + firstX * m_zoom; x < visible.right(); x += m_zoom)
            p.drawLine(QPointF(x, visible.top()), QPointF(x, visible.bottom()));
        for (double y = m_offset.y() + firstY * m_zoom; y < visible.bottom(); y += m_zoom)
            p.drawLine(QPointF(visible.left(), y), QPointF(visible.right(), y));
    }

    QImage m_image;
    QPixmap m_pixmap;
    QPixmap m_scaled;
#ifdef BATCODE_HAS_SVG
    std::unique_ptr<QSvgRenderer> m_svg;
#endif
    QSize m_size;
    double m_zoom = 1.0;
    QPointF m_offset;
    bool m_fit = true;
    QString m_message;
    QBrush m_checker;
    bool m_dragging = false;
    QPointF m_lastMouse;
};

// ---------------------------------------------------------------------------
// ImageViewer
// ---------------------------------------------------------------------------
ImageViewer::ImageViewer(QWidget *parent)
    : FileViewer(parent)
    , m_canvas(new ImageCanvas(this))
{
    // Sin el tope de 256 MB de Qt: texturas de 16K y fotos enormes también se abren
    QImageReader::setAllocationLimit(0);
    setFocusProxy(m_canvas);

    m_toolbar = new QWidget(this);
    m_toolbar->setObjectName(QStringLiteral("viewerToolbar"));
    m_toolbar->setAttribute(Qt::WA_StyledBackground);
    m_toolbar->setStyleSheet(toolbarStyle());
    auto *bar = new QHBoxLayout(m_toolbar);
    bar->setContentsMargins(8, 4, 8, 4);
    bar->setSpacing(4);
    auto button = [this, bar](const QString &text, const QString &tip) {
        auto *b = new QToolButton(m_toolbar);
        b->setText(text);
        b->setToolTip(tip);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::NoFocus);
        bar->addWidget(b);
        return b;
    };
    m_fitButton = button(tr("Ajustar"), tr("Ajustar a la ventana (F)"));
    m_actualButton = button(tr("100 %"), tr("Tamaño real (1)"));
    m_zoomOutButton = button(QStringLiteral("−"), tr("Alejar (-)"));
    m_zoomLabel = new QLabel(m_toolbar);
    m_zoomLabel->setMinimumWidth(m_zoomLabel->fontMetrics().horizontalAdvance(QStringLiteral("10000 %")));
    m_zoomLabel->setAlignment(Qt::AlignCenter);
    bar->addWidget(m_zoomLabel);
    m_zoomInButton = button(QStringLiteral("+"), tr("Acercar (+)"));
    bar->addStretch(1);
    m_prevButton = button(QStringLiteral("◀"), tr("Imagen anterior (←)"));
    m_frameLabel = new QLabel(m_toolbar);
    bar->addWidget(m_frameLabel);
    m_nextButton = button(QStringLiteral("▶"), tr("Imagen siguiente (→)"));
    m_playButton = button(tr("Pausa"), tr("Reproducir o pausar la animación (Espacio)"));
    // Ancho fijo para que no salte al cambiar entre "Pausa" y "Reproducir"
    m_playButton->setMinimumWidth(qMax(m_playButton->fontMetrics().horizontalAdvance(tr("Pausa")),
                                       m_playButton->fontMetrics().horizontalAdvance(tr("Reproducir")))
                                  + 24);

    auto *status = new QWidget(this);
    status->setObjectName(QStringLiteral("viewerToolbar"));
    status->setAttribute(Qt::WA_StyledBackground);
    status->setStyleSheet(toolbarStyle());
    auto *statusLayout = new QHBoxLayout(status);
    statusLayout->setContentsMargins(10, 3, 10, 3);
    m_infoLabel = new QLabel(status);
    m_infoLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_pixelLabel = new QLabel(status);
    m_pixelLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    statusLayout->addWidget(m_infoLabel, 1);
    statusLayout->addWidget(m_pixelLabel);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_toolbar);
    layout->addWidget(m_canvas, 1);
    layout->addWidget(status);

    m_canvas->onZoomChanged = [this] { updateToolbar(); };
    m_canvas->onHover = [this](const QPoint &p) { showPixel(p); };
    connect(m_fitButton, &QToolButton::clicked, this, [this] { m_canvas->fitToWindow(); });
    connect(m_actualButton, &QToolButton::clicked, this,
            [this] { m_canvas->actualSize(QPointF(m_canvas->width() / 2.0, m_canvas->height() / 2.0)); });
    connect(m_zoomInButton, &QToolButton::clicked, this, [this] { m_canvas->zoomBy(1.25); });
    connect(m_zoomOutButton, &QToolButton::clicked, this, [this] { m_canvas->zoomBy(0.8); });
    connect(m_prevButton, &QToolButton::clicked, this, [this] { showFrame(m_frame - 1); });
    connect(m_nextButton, &QToolButton::clicked, this, [this] { showFrame(m_frame + 1); });
    connect(m_playButton, &QToolButton::clicked, this, [this] {
        if (m_movie)
            m_movie->setPaused(m_movie->state() == QMovie::Running);
        updateToolbar();
    });
    updateToolbar();
}

ImageViewer::~ImageViewer()
{
    if (m_movie)
        m_movie->stop();
}

bool ImageViewer::load(const QString &path, QString *error)
{
    const QFileInfo info(path);
    m_name = info.fileName();
    m_fileSize = info.size();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        showError(file.errorString());
        if (error)
            *error = file.errorString();
        return false;
    }
    return loadBytes(file.readAll(), info.suffix(), error);
}

bool ImageViewer::loadData(const QByteArray &data, const QString &suffix, const QString &name, QString *error)
{
    m_name = name;
    m_fileSize = data.size();
    return loadBytes(data, suffix, error);
}

bool ImageViewer::loadBytes(const QByteArray &bytes, const QString &suffixIn, QString *error)
{
    const bool keepView = !m_frames.isEmpty() && !m_canvas->isFit();   // recarga: no se pierde el zoom
    if (m_movie) {
        m_movie->stop();
        delete m_movie;
    }
    m_movieBuffer.close();
    m_frames.clear();
    m_frame = 0;
    m_vector = false;
    m_highDynamicRange = false;
    m_error.clear();
    m_formatName.clear();
    const QString suffix = suffixIn.toLower();

    // 1) Decodificadores propios (DDS, TGA, HDR, EXR, PSD)
    const auto *raw = reinterpret_cast<const unsigned char *>(bytes.constData());
    const ImageDecode::Format own = ImageDecode::formatFor(suffix.toStdString(), raw, std::size_t(bytes.size()));
    if (own != ImageDecode::Format::Unknown) {
        const std::vector<unsigned char> data(raw, raw + bytes.size());
        const ImageDecode::Inflate inflate = [](const unsigned char *src, std::size_t srcLen, unsigned char *dst,
                                                std::size_t dstLen) {
            if (dstLen > 0x7fffffffu || srcLen > 0x7fffffffu)
                return false;
            QByteArray input(qsizetype(srcLen + 4), Qt::Uninitialized);
            const quint32 size = quint32(dstLen);
            input[0] = char((size >> 24) & 0xff);
            input[1] = char((size >> 16) & 0xff);
            input[2] = char((size >> 8) & 0xff);
            input[3] = char(size & 0xff);
            std::memcpy(input.data() + 4, src, srcLen);
            const QByteArray out = qUncompress(input);
            if (std::size_t(out.size()) != dstLen)
                return false;
            std::memcpy(dst, out.constData(), dstLen);
            return true;
        };
        ImageDecode::Image image;
        std::string message;
        if (ImageDecode::decode(own, data, inflate, &image, &message)) {
            const QImage view(image.rgba.data(), image.width, image.height, image.width * 4,
                              QImage::Format_RGBA8888);
            m_frames << view.copy();
            m_formatName = QString::fromStdString(image.description);
            m_highDynamicRange = image.highDynamicRange;
            m_canvas->setImage(m_frames.first(), !keepView);
            updateToolbar();
            updateInfo();
            return true;
        }
        if (own != ImageDecode::Format::Tga) {   // los TGA raros aún los puede abrir Qt
            showError(QCoreApplication::translate("ImageDecode", message.c_str()));
            if (error)
                *error = m_error;
            return false;
        }
    }

#ifdef BATCODE_HAS_SVG
    // 2) SVG: vectorial, nítido a cualquier zoom
    if (suffix == QLatin1String("svg") || suffix == QLatin1String("svgz")) {
        auto renderer = std::make_unique<QSvgRenderer>(bytes);
        if (renderer->isValid()) {
            m_vector = true;
            m_formatName = suffix.toUpper();
            m_canvas->setSvg(std::move(renderer));
            updateToolbar();
            updateInfo();
            return true;
        }
        showError(tr("El SVG no es válido o tiene errores."));
        if (error)
            *error = m_error;
        return false;
    }
#endif

    // 3) Qt y sus plugins
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, suffix.toLatin1());
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(true);   // orientación EXIF de las fotos
    const QByteArray format = reader.format();
    m_formatName = QString::fromLatin1(format).toUpper();
    const int count = reader.imageCount();

    if (reader.supportsAnimation() && count > 1) {
        m_movieData = bytes;
        m_movieBuffer.setBuffer(&m_movieData);
        m_movieBuffer.open(QIODevice::ReadOnly);
        m_movie = new QMovie(&m_movieBuffer, format, this);
        m_movie->setCacheMode(QMovie::CacheAll);
        connect(m_movie, &QMovie::frameChanged, this, [this](int) {
            if (m_movie)
                m_canvas->setImage(m_movie->currentImage(), false);
            updateToolbar();
        });
        if (m_movie->jumpToFrame(0) && !m_movie->currentImage().isNull()) {
            m_canvas->setImage(m_movie->currentImage(), !keepView);
            m_movie->start();
            updateToolbar();
            updateInfo();
            return true;
        }
        delete m_movie;
        m_movieBuffer.close();
        buffer.seek(0);
    }

    const int wanted = qBound(1, count, 256);
    for (int i = 0; i < wanted; ++i) {
        const QImage image = reader.read();
        if (image.isNull())
            break;
        m_frames << image;
    }
    if (m_frames.isEmpty()) {
        showError(tr("No se pudo leer la imagen: %1").arg(reader.errorString()));
        if (error)
            *error = m_error;
        return false;
    }
    m_canvas->setImage(m_frames.first(), !keepView);
    updateToolbar();
    updateInfo();
    return true;
}

void ImageViewer::showFrame(int index)
{
    if (m_movie) {
        // Animación en pausa: avanzar o retroceder fotograma a fotograma
        m_movie->setPaused(true);
        const int frames = m_movie->frameCount();
        if (frames > 0)
            m_movie->jumpToFrame((index % frames + frames) % frames);
        m_canvas->setImage(m_movie->currentImage(), false);
        updateToolbar();
        return;
    }
    if (m_frames.size() < 2)
        return;
    m_frame = (index % int(m_frames.size()) + int(m_frames.size())) % int(m_frames.size());
    // Cada imagen de un ICO puede tener otro tamaño: se vuelve a ajustar
    m_canvas->setImage(m_frames.at(m_frame), m_frames.at(m_frame).size() != m_canvas->sourceSize());
    updateToolbar();
    updateInfo();
}

void ImageViewer::updateToolbar()
{
    const bool hasImage = !m_canvas->sourceSize().isEmpty();
    m_fitButton->setEnabled(hasImage);
    m_actualButton->setEnabled(hasImage);
    m_zoomInButton->setEnabled(hasImage);
    m_zoomOutButton->setEnabled(hasImage);
    m_zoomLabel->setText(hasImage ? QStringLiteral("%1 %").arg(qRound(m_canvas->zoom() * 100)) : QString());

    const bool multi = m_frames.size() > 1;
    const bool animated = !m_movie.isNull();
    m_prevButton->setVisible(multi || animated);
    m_nextButton->setVisible(multi || animated);
    m_frameLabel->setVisible(multi || animated);
    m_playButton->setVisible(animated);
    if (animated) {
        const int frames = m_movie->frameCount();
        m_frameLabel->setText(frames > 0 ? QStringLiteral("%1 / %2").arg(m_movie->currentFrameNumber() + 1).arg(frames)
                                         : QString::number(m_movie->currentFrameNumber() + 1));
        m_playButton->setText(m_movie->state() == QMovie::Running ? tr("Pausa") : tr("Reproducir"));
    } else if (multi) {
        m_frameLabel->setText(QStringLiteral("%1 / %2").arg(m_frame + 1).arg(m_frames.size()));
    }
}

void ImageViewer::updateInfo()
{
    const QSize size = m_canvas->sourceSize();
    QStringList parts;
    if (!size.isEmpty())
        parts << QStringLiteral("%1 × %2").arg(size.width()).arg(size.height());
    if (!m_formatName.isEmpty())
        parts << m_formatName;
    if (m_vector) {
        parts << tr("vectorial");
    } else if (!m_canvas->image().isNull()) {
        const QImage &image = m_canvas->image();
        parts << (image.hasAlphaChannel() ? tr("%1 bits con alfa") : tr("%1 bits")).arg(image.depth());
    }
    if (m_highDynamicRange)
        parts << tr("HDR mostrado en sRGB");
    if (m_movie && m_movie->frameCount() > 0)
        parts << tr("%1 fotogramas").arg(m_movie->frameCount());
    if (m_frames.size() > 1)
        parts << tr("%1 imágenes").arg(m_frames.size());
    parts << formatFileSize(m_fileSize);
    const QString text = parts.join(QStringLiteral(" · "));
    m_infoLabel->setText(text);
    setSummary(text);
}

void ImageViewer::showPixel(const QPoint &pos)
{
    const QImage &image = m_canvas->image();
    if (pos.x() < 0 || image.isNull() || !image.rect().contains(pos)) {
        m_pixelLabel->clear();
        return;
    }
    const QColor c = image.pixelColor(pos);
    QString hex = QStringLiteral("#%1%2%3")
                      .arg(c.red(), 2, 16, QLatin1Char('0'))
                      .arg(c.green(), 2, 16, QLatin1Char('0'))
                      .arg(c.blue(), 2, 16, QLatin1Char('0'));
    if (image.hasAlphaChannel())
        hex += QStringLiteral("%1").arg(c.alpha(), 2, 16, QLatin1Char('0'));
    m_pixelLabel->setText(QStringLiteral("%1, %2  ·  %3  ·  RGBA(%4, %5, %6, %7)")
                              .arg(pos.x())
                              .arg(pos.y())
                              .arg(hex.toUpper())
                              .arg(c.red())
                              .arg(c.green())
                              .arg(c.blue())
                              .arg(c.alpha()));
}

void ImageViewer::showError(const QString &message)
{
    m_error = message;
    m_canvas->showMessage(tr("No se puede mostrar %1\n\n%2").arg(m_name, message));
    m_infoLabel->setText(formatFileSize(m_fileSize));
    setSummary(m_name);
    updateToolbar();
}

void ImageViewer::keyPressEvent(QKeyEvent *event)
{
    const QPointF center(m_canvas->width() / 2.0, m_canvas->height() / 2.0);
    switch (event->key()) {
    case Qt::Key_F:
    case Qt::Key_0:
        m_canvas->fitToWindow();
        return;
    case Qt::Key_1:
        m_canvas->actualSize(center);
        return;
    case Qt::Key_Plus:
    case Qt::Key_Equal:
        m_canvas->zoomBy(1.25);
        return;
    case Qt::Key_Minus:
        m_canvas->zoomBy(0.8);
        return;
    case Qt::Key_Left:
    case Qt::Key_PageUp:
        showFrame(m_movie ? m_movie->currentFrameNumber() - 1 : m_frame - 1);
        return;
    case Qt::Key_Right:
    case Qt::Key_PageDown:
        showFrame(m_movie ? m_movie->currentFrameNumber() + 1 : m_frame + 1);
        return;
    case Qt::Key_Space:
        if (m_movie) {
            m_movie->setPaused(m_movie->state() == QMovie::Running);
            updateToolbar();
            return;
        }
        break;
    default:
        break;
    }
    FileViewer::keyPressEvent(event);
}
