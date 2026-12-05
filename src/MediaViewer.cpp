#include "MediaViewer.h"

#include "Theme.h"

#include <QAudioBuffer>
#include <QAudioDecoder>
#include <QAudioFormat>
#include <QAudioOutput>
#include <QComboBox>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMediaFormat>
#include <QMediaMetaData>
#include <QMediaPlayer>
#include <QMouseEvent>
#include <QPainter>
#include <QSettings>
#include <QSlider>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>
#include <QVideoWidget>

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

QPointer<MediaViewer> MediaViewer::s_playing;

// ---------------------------------------------------------------------------
// Forma de onda: picos cada 20 ms; clic o arrastre = saltar a ese punto
// ---------------------------------------------------------------------------
class WaveformWidget : public QWidget
{
public:
    static constexpr qint64 kBinMs = 20;

    explicit WaveformWidget(QWidget *parent) : QWidget(parent)
    {
        setMinimumHeight(90);
        setCursor(Qt::PointingHandCursor);
    }

    std::function<void(qint64)> onSeek;
    std::vector<float> peaks;   // 0..1

    void setDuration(qint64 ms)
    {
        m_duration = ms;
        update();
    }
    void setPosition(qint64 ms)
    {
        m_position = ms;
        update();
    }
    void setDecoding(bool decoding)
    {
        m_decoding = decoding;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        const Theme::Colors &c = Theme::colors();
        QPainter p(this);
        p.fillRect(rect(), c.backgroundAlt);
        const int w = width(), h = height();
        const int mid = h / 2;
        const double total = m_duration > 0 ? double(m_duration) : double(peaks.size() * kBinMs);
        const int playedX = total > 0 ? int(double(m_position) / total * w) : 0;
        if (peaks.empty()) {
            p.setPen(c.border);
            p.drawLine(0, mid, w, mid);
            if (m_decoding) {
                p.setPen(c.muted);
                p.drawText(rect(), Qt::AlignCenter, QObject::tr("Calculando la forma de onda…"));
            }
        } else {
            const double binsPerPixel = total > 0 ? (total / kBinMs) / w : 1.0;
            for (int x = 0; x < w; ++x) {
                const std::size_t first = std::size_t(x * binsPerPixel);
                const std::size_t last = std::max(first + 1, std::size_t((x + 1) * binsPerPixel));
                float peak = 0.0f;
                for (std::size_t i = first; i < last && i < peaks.size(); ++i)
                    peak = std::max(peak, peaks[i]);
                const int half = std::max(1, int(peak * (h / 2 - 4)));
                p.setPen(x < playedX ? c.accent : c.muted);
                p.drawLine(x, mid - half, x, mid + half);
            }
        }
        if (total > 0) {
            p.setPen(QPen(c.foreground, 1));
            p.drawLine(playedX, 0, playedX, h);
        }
    }

    void mousePressEvent(QMouseEvent *event) override { seekTo(event->position().x()); }
    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (event->buttons() & Qt::LeftButton)
            seekTo(event->position().x());
    }

private:
    void seekTo(double x)
    {
        const double total = m_duration > 0 ? double(m_duration) : double(peaks.size() * kBinMs);
        if (onSeek && total > 0 && width() > 0)
            onSeek(qint64(qBound(0.0, x / width(), 1.0) * total));
    }

    qint64 m_duration = 0;
    qint64 m_position = 0;
    bool m_decoding = false;
};

// Iconos de reproducir/pausa dibujados a mano: con caracteres (▶ / ❚❚) cada uno sale de una
// fuente distinta y el botón cambia de tamaño
static QIcon playPauseIcon(bool pause, const QColor &color)
{
    constexpr int size = 16;
    QIcon icon;
    for (qreal dpr : {1.0, 1.5, 2.0, 3.0}) {
        QPixmap pixmap(QSize(size, size) * dpr);
        pixmap.setDevicePixelRatio(dpr);
        pixmap.fill(Qt::transparent);
        QPainter p(&pixmap);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        if (pause) {
            p.drawRoundedRect(QRectF(3.5, 2.5, 3.5, 11), 1, 1);
            p.drawRoundedRect(QRectF(9, 2.5, 3.5, 11), 1, 1);
        } else {
            const QPointF triangle[3] = {QPointF(4, 2.5), QPointF(13.5, 8), QPointF(4, 13.5)};
            p.drawPolygon(triangle, 3);
        }
        p.end();
        icon.addPixmap(pixmap);
    }
    return icon;
}

// ---------------------------------------------------------------------------
// Barra de avance: un clic salta a ese punto y se puede arrastrar desde ahí
// (QSlider por defecto solo avanza un "paso" al hacer clic fuera del tirador)
// ---------------------------------------------------------------------------
class SeekSlider : public QSlider
{
public:
    explicit SeekSlider(QWidget *parent) : QSlider(Qt::Horizontal, parent)
    {
        setMouseTracking(true);
        setMinimumHeight(20);
        setCursor(Qt::PointingHandCursor);
    }

    std::function<QString(int)> describe;   // texto del tooltip para un valor (el tiempo)

protected:
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton || maximum() <= minimum()) {
            event->ignore();
            return;
        }
        setSliderDown(true);   // emite sliderPressed
        moveTo(event->position().x());
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (isSliderDown())
            moveTo(event->position().x());
        if (describe && maximum() > minimum())
            QToolTip::showText(event->globalPosition().toPoint(), describe(valueAt(event->position().x())), this);
        event->accept();
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && isSliderDown()) {
            moveTo(event->position().x());
            setSliderDown(false);   // emite sliderReleased
        }
        event->accept();
    }

private:
    int valueAt(double x) const
    {
        const double margin = 7.0;   // medio tirador
        const double ratio = qBound(0.0, (x - margin) / qMax(1.0, width() - 2 * margin), 1.0);
        return minimum() + int(std::llround(ratio * (double(maximum()) - double(minimum()))));
    }

    void moveTo(double x)
    {
        setSliderPosition(valueAt(x));   // con el tirador pulsado emite sliderMoved
    }
};

// ---------------------------------------------------------------------------
// MediaViewer
// ---------------------------------------------------------------------------
MediaViewer::MediaViewer(bool video, QWidget *parent)
    : FileViewer(parent)
    , m_isVideo(video)
    , m_player(new QMediaPlayer(this))
    , m_audio(new QAudioOutput(this))
{
    const Theme::Colors &c = Theme::colors();
    setFocusPolicy(Qt::StrongFocus);
    m_player->setAudioOutput(m_audio);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    if (m_isVideo) {
        m_video = new QVideoWidget(this);
        m_video->setAspectRatioMode(Qt::KeepAspectRatio);
        QPalette p = m_video->palette();
        p.setColor(QPalette::Window, Qt::black);
        m_video->setPalette(p);
        m_video->setAutoFillBackground(true);
        m_video->installEventFilter(this);
        m_player->setVideoOutput(m_video);
        layout->addWidget(m_video, 1);
    } else {
        auto *page = new QWidget(this);
        page->setAutoFillBackground(true);
        QPalette pp = page->palette();
        pp.setColor(QPalette::Window, c.background);
        page->setPalette(pp);
        auto *pageLayout = new QVBoxLayout(page);
        pageLayout->setContentsMargins(40, 30, 40, 20);
        pageLayout->setSpacing(10);
        pageLayout->addStretch(1);
        m_cover = new QLabel(page);
        m_cover->setFixedSize(220, 220);
        m_cover->setAlignment(Qt::AlignCenter);
        m_cover->setStyleSheet(QStringLiteral("background: %1; border: 1px solid %2; border-radius: 6px; color: %3;"
                                              " font-size: 72px;")
                                   .arg(c.panel.name(), c.border.name(), c.muted.name()));
        m_cover->setText(QStringLiteral("♪"));
        pageLayout->addWidget(m_cover, 0, Qt::AlignHCenter);
        m_title = new QLabel(page);
        m_title->setAlignment(Qt::AlignCenter);
        m_title->setWordWrap(true);
        m_title->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QFont titleFont = m_title->font();
        titleFont.setPointSizeF(titleFont.pointSizeF() * 1.5);
        titleFont.setBold(true);
        m_title->setFont(titleFont);
        pageLayout->addWidget(m_title);
        m_subtitle = new QLabel(page);
        m_subtitle->setAlignment(Qt::AlignCenter);
        m_subtitle->setWordWrap(true);
        m_subtitle->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QPalette sp = m_subtitle->palette();
        sp.setColor(QPalette::WindowText, c.muted);
        m_subtitle->setPalette(sp);
        pageLayout->addWidget(m_subtitle);
        pageLayout->addSpacing(10);
        m_wave = new WaveformWidget(page);
        m_wave->onSeek = [this](qint64 ms) { m_player->setPosition(ms); };
        pageLayout->addWidget(m_wave);
        pageLayout->addStretch(1);
        layout->addWidget(page, 1);
    }

    m_message = new QLabel(this);
    m_message->setAlignment(Qt::AlignCenter);
    m_message->setWordWrap(true);
    m_message->setStyleSheet(QStringLiteral("color: %1; padding: 6px;").arg(c.removed.name()));
    m_message->hide();
    layout->addWidget(m_message);

    // Controles
    auto *controls = new QWidget(this);
    controls->setObjectName(QStringLiteral("viewerToolbar"));
    controls->setAttribute(Qt::WA_StyledBackground);
    controls->setStyleSheet(
        toolbarStyle()
        + QStringLiteral("QSlider::groove:horizontal { height: 6px; background: %1; border-radius: 3px; }"
                         "QSlider::sub-page:horizontal { background: %2; border-radius: 3px; }"
                         "QSlider::handle:horizontal { width: 14px; margin: -5px 0; border-radius: 7px;"
                         " background: %3; }"
                         "QSlider::handle:horizontal:hover { background: %2; }")
              .arg(c.border.name(), c.accent.name(), c.foreground.name()));
    auto *controlsLayout = new QVBoxLayout(controls);
    controlsLayout->setContentsMargins(10, 6, 10, 6);
    controlsLayout->setSpacing(4);
    auto *seek = new SeekSlider(controls);
    seek->describe = [](int ms) { return formatDuration(ms); };
    m_seek = seek;
    m_seek->setFocusPolicy(Qt::NoFocus);
    m_seek->setRange(0, 0);
    m_seek->setPageStep(5000);
    controlsLayout->addWidget(m_seek);
    auto *row = new QHBoxLayout;
    row->setSpacing(6);
    auto button = [controls, row](const QString &text, const QString &tip) {
        auto *b = new QToolButton(controls);
        b->setText(text);
        b->setToolTip(tip);
        b->setCursor(Qt::PointingHandCursor);
        b->setFocusPolicy(Qt::NoFocus);
        row->addWidget(b);
        return b;
    };
    m_playButton = button(QString(), tr("Reproducir / pausa (Espacio)"));
    m_playButton->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_playButton->setIconSize(QSize(16, 16));
    m_playButton->setFixedSize(36, 28);   // mismo hueco en los dos estados
    m_time = new QLabel(QStringLiteral("0:00 / 0:00"), controls);
    m_time->setMinimumWidth(m_time->fontMetrics().horizontalAdvance(QStringLiteral("00:00:00 / 00:00:00")));
    row->addWidget(m_time);
    m_loopButton = button(tr("Repetir"), tr("Repetir al terminar (L)"));
    m_loopButton->setCheckable(true);
    m_speed = new QComboBox(controls);
    m_speed->setFocusPolicy(Qt::NoFocus);
    m_speed->setToolTip(tr("Velocidad de reproducción"));
    for (double rate : {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0})
        m_speed->addItem(QStringLiteral("%1×").arg(QLocale().toString(rate)), rate);
    m_speed->setCurrentIndex(3);
    row->addWidget(m_speed);
    row->addStretch(1);
    m_muteButton = button(tr("Silencio"), tr("Silenciar (M)"));
    m_muteButton->setCheckable(true);
    m_volume = new QSlider(Qt::Horizontal, controls);
    m_volume->setFocusPolicy(Qt::NoFocus);
    m_volume->setRange(0, 100);
    m_volume->setFixedWidth(110);
    m_volume->setToolTip(tr("Volumen (↑/↓)"));
    row->addWidget(m_volume);
    if (m_isVideo)
        m_fullButton = button(tr("Pantalla completa"), tr("Pantalla completa (F o doble clic; Esc para salir)"));
    controlsLayout->addLayout(row);
    layout->addWidget(controls);

    // Volumen recordado entre sesiones
    QSettings settings;
    const int volume = settings.value(QStringLiteral("media/volume"), 80).toInt();
    m_volume->setValue(volume);
    m_audio->setVolume(float(volume) / 100.0f);
    m_audio->setMuted(settings.value(QStringLiteral("media/muted"), false).toBool());
    m_muteButton->setChecked(m_audio->isMuted());

    connect(m_playButton, &QToolButton::clicked, this, &MediaViewer::togglePlay);
    connect(m_loopButton, &QToolButton::toggled, this, [this](bool on) {
        m_player->setLoops(on ? QMediaPlayer::Infinite : QMediaPlayer::Once);
    });
    connect(m_speed, &QComboBox::currentIndexChanged, this,
            [this] { m_player->setPlaybackRate(m_speed->currentData().toDouble()); });
    connect(m_muteButton, &QToolButton::toggled, this, [this](bool on) {
        m_audio->setMuted(on);
        QSettings().setValue(QStringLiteral("media/muted"), on);
    });
    connect(m_volume, &QSlider::valueChanged, this, [this](int value) {
        m_audio->setVolume(float(value) / 100.0f);
        QSettings().setValue(QStringLiteral("media/volume"), value);
    });
    if (m_fullButton)
        connect(m_fullButton, &QToolButton::clicked, this, &MediaViewer::toggleFullScreen);

    connect(m_seek, &QSlider::sliderPressed, this, [this] { m_userSeeking = true; });
    connect(m_seek, &QSlider::sliderMoved, this, [this](int value) {
        // Mientras se arrastra: el vídeo va a ese punto y el tiempo muestra el segundo elegido
        m_player->setPosition(value);
        m_time->setText(QStringLiteral("%1 / %2").arg(formatDuration(value), formatDuration(m_player->duration())));
        if (m_wave)
            m_wave->setPosition(value);
    });
    connect(m_seek, &QSlider::sliderReleased, this, [this] {
        m_player->setPosition(m_seek->value());
        m_userSeeking = false;
    });

    connect(m_player, &QMediaPlayer::durationChanged, this, [this](qint64 duration) {
        m_seek->setRange(0, int(qMin<qint64>(duration, INT_MAX)));
        if (m_wave)
            m_wave->setDuration(duration);
        updateTime();
        updateSummary();
    });
    connect(m_player, &QMediaPlayer::positionChanged, this, [this](qint64 position) {
        if (!m_userSeeking)
            m_seek->setValue(int(qMin<qint64>(position, INT_MAX)));
        if (m_wave)
            m_wave->setPosition(position);
        updateTime();
    });
    connect(m_player, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState state) {
        if (state == QMediaPlayer::PlayingState) {
            // Solo suena uno a la vez: el anterior se pausa
            if (s_playing && s_playing != this)
                s_playing->m_player->pause();
            s_playing = this;
        }
        updatePlayButton();
    });
    connect(m_player, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus status) {
        // Vídeo recién cargado: se muestra el primer fotograma, en pausa
        if (status == QMediaPlayer::LoadedMedia && m_isVideo
            && m_player->playbackState() == QMediaPlayer::StoppedState && m_player->position() == 0)
            m_player->pause();
        if (status == QMediaPlayer::InvalidMedia && m_message->isHidden()) {
            m_message->setText(tr("No se puede reproducir este archivo (formato o códec no soportado)."));
            m_message->show();
        }
    });
    connect(m_player, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error, const QString &text) {
        m_message->setText(tr("No se puede reproducir: %1").arg(text));
        m_message->show();
    });
    connect(m_player, &QMediaPlayer::metaDataChanged, this, &MediaViewer::updateMetaData);
    updatePlayButton();
}

MediaViewer::~MediaViewer()
{
    if (m_decoder)
        m_decoder->stop();
    m_player->stop();   // al cerrar la pestaña deja de sonar
}

bool MediaViewer::load(const QString &path, QString *)
{
    const bool reload = !m_path.isEmpty();
    const qint64 position = m_player->position();
    const bool wasPlaying = m_player->playbackState() == QMediaPlayer::PlayingState;
    m_path = path;
    m_message->hide();
    m_codecInfo.clear();
    m_player->stop();
    m_player->setSource(QUrl::fromLocalFile(path));
    if (reload) {   // cambió en disco: se sigue por donde iba
        m_player->setPosition(position);
        if (wasPlaying)
            m_player->play();
    }
    if (m_title) {
        m_title->setText(QFileInfo(path).completeBaseName());
        m_subtitle->clear();
        m_cover->setPixmap(QPixmap());
        m_cover->setText(QStringLiteral("♪"));
    }
    updateSummary();
    if (m_wave)
        startWaveform();
    return true;
}

void MediaViewer::togglePlay()
{
    if (m_player->playbackState() == QMediaPlayer::PlayingState)
        m_player->pause();
    else
        m_player->play();
}

void MediaViewer::seekBy(qint64 ms)
{
    const qint64 duration = m_player->duration();
    qint64 target = m_player->position() + ms;
    target = qMax<qint64>(0, duration > 0 ? qMin(target, duration) : target);
    m_player->setPosition(target);
}

void MediaViewer::setVolumePercent(int percent)
{
    m_volume->setValue(qBound(0, percent, 100));
    if (m_muteButton->isChecked() && percent > 0)
        m_muteButton->setChecked(false);
}

void MediaViewer::toggleMute()
{
    m_muteButton->toggle();
}

void MediaViewer::toggleFullScreen()
{
    if (!m_video)
        return;
    m_video->setFullScreen(!m_video->isFullScreen());
    if (m_video->isFullScreen())
        m_video->setFocus();
}

void MediaViewer::updatePlayButton()
{
    const bool playing = m_player->playbackState() == QMediaPlayer::PlayingState;
    m_playButton->setIcon(playPauseIcon(playing, Theme::colors().foreground));
}

void MediaViewer::updateTime()
{
    m_time->setText(QStringLiteral("%1 / %2").arg(formatDuration(m_player->position()),
                                                   formatDuration(m_player->duration())));
}

void MediaViewer::updateMetaData()
{
    const QMediaMetaData meta = m_player->metaData();
    QStringList codecs;
    if (m_isVideo) {
        const QVariant codec = meta.value(QMediaMetaData::VideoCodec);
        if (codec.isValid()) {
            const QString name = QMediaFormat::videoCodecName(codec.value<QMediaFormat::VideoCodec>());
            if (!name.isEmpty())
                codecs << name;
        }
    }
    const QVariant audioCodec = meta.value(QMediaMetaData::AudioCodec);
    if (audioCodec.isValid()) {
        const QString name = QMediaFormat::audioCodecName(audioCodec.value<QMediaFormat::AudioCodec>());
        if (!name.isEmpty())
            codecs << name;
    }
    m_codecInfo = codecs.join(QStringLiteral(" / "));
    if (m_isVideo) {
        const QSize resolution = meta.value(QMediaMetaData::Resolution).toSize();
        if (resolution.isValid())
            m_codecInfo = QStringLiteral("%1 × %2%3")
                              .arg(resolution.width())
                              .arg(resolution.height())
                              .arg(m_codecInfo.isEmpty() ? QString() : QStringLiteral(" · ") + m_codecInfo);
    }

    if (m_title) {
        const QString title = meta.stringValue(QMediaMetaData::Title);
        if (!title.isEmpty())
            m_title->setText(title);
        QStringList sub;
        QString artist = meta.stringValue(QMediaMetaData::ContributingArtist);
        if (artist.isEmpty())
            artist = meta.stringValue(QMediaMetaData::AlbumArtist);
        if (!artist.isEmpty())
            sub << artist;
        const QString album = meta.stringValue(QMediaMetaData::AlbumTitle);
        if (!album.isEmpty())
            sub << album;
        m_subtitle->setText(sub.join(QStringLiteral(" — ")));
        QImage cover = meta.value(QMediaMetaData::CoverArtImage).value<QImage>();
        if (cover.isNull())
            cover = meta.value(QMediaMetaData::ThumbnailImage).value<QImage>();
        if (!cover.isNull()) {
            m_cover->setText(QString());
            m_cover->setPixmap(QPixmap::fromImage(
                cover.scaled(m_cover->size() - QSize(4, 4), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
        }
    }
    updateSummary();
}

void MediaViewer::updateSummary()
{
    QStringList parts{m_isVideo ? tr("Vídeo") : tr("Audio")};
    if (!m_codecInfo.isEmpty())
        parts << m_codecInfo;
    if (m_player->duration() > 0)
        parts << formatDuration(m_player->duration());
    if (!m_path.isEmpty())
        parts << formatFileSize(QFileInfo(m_path).size());
    setSummary(parts.join(QStringLiteral(" · ")));
}

void MediaViewer::startWaveform()
{
    // Se decodifica el audio en segundo plano (mono, 8 kHz basta para los picos)
    if (m_decoder) {
        m_decoder->stop();
        m_decoder->deleteLater();
    }
    m_wave->peaks.clear();
    m_wave->setDecoding(true);
    m_decoder = new QAudioDecoder(this);
    QAudioFormat format;
    format.setSampleFormat(QAudioFormat::Float);
    format.setChannelCount(1);
    format.setSampleRate(8000);
    m_decoder->setAudioFormat(format);
    m_decoder->setSource(QUrl::fromLocalFile(m_path));
    QAudioDecoder *decoder = m_decoder;
    connect(decoder, &QAudioDecoder::bufferReady, this, [this, decoder] {
        const QAudioBuffer buffer = decoder->read();
        if (!buffer.isValid())
            return;
        const QAudioFormat f = buffer.format();
        const int channels = qMax(1, f.channelCount());
        const int rate = f.sampleRate();
        if (rate <= 0)
            return;
        const qsizetype frames = buffer.frameCount();
        const qint64 startUs = buffer.startTime();
        std::vector<float> &peaks = m_wave->peaks;
        auto sampleAt = [&](qsizetype i) -> float {
            switch (f.sampleFormat()) {
            case QAudioFormat::Float: return std::fabs(buffer.constData<float>()[i]);
            case QAudioFormat::Int16: return std::fabs(buffer.constData<qint16>()[i] / 32768.0f);
            case QAudioFormat::Int32: return std::fabs(float(buffer.constData<qint32>()[i]) / 2147483648.0f);
            case QAudioFormat::UInt8: return std::fabs((buffer.constData<quint8>()[i] - 128) / 128.0f);
            default: return 0.0f;
            }
        };
        for (qsizetype frame = 0; frame < frames; ++frame) {
            const qint64 us = startUs + frame * 1000000 / rate;
            const std::size_t bin = std::size_t(qMax<qint64>(0, us / (WaveformWidget::kBinMs * 1000)));
            if (bin >= peaks.size())
                peaks.resize(bin + 1, 0.0f);
            float peak = 0.0f;
            for (int ch = 0; ch < channels; ++ch)
                peak = std::max(peak, sampleAt(frame * channels + ch));
            peaks[bin] = std::max(peaks[bin], std::min(peak, 1.0f));
        }
        if (!m_waveTimer->isActive())
            m_waveTimer->start();
    });
    connect(decoder, &QAudioDecoder::finished, this, [this] {
        m_wave->setDecoding(false);
        m_wave->update();
    });
    if (!m_waveTimer) {
        m_waveTimer = new QTimer(this);
        m_waveTimer->setSingleShot(true);
        m_waveTimer->setInterval(250);   // se repinta a ratos mientras se decodifica
        connect(m_waveTimer, &QTimer::timeout, this, [this] { m_wave->update(); });
    }
    decoder->start();
}

bool MediaViewer::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_video) {
        if (event->type() == QEvent::MouseButtonDblClick) {
            toggleFullScreen();
            return true;
        }
        if (event->type() == QEvent::KeyPress && m_video->isFullScreen()) {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Escape || key->key() == Qt::Key_F || key->key() == Qt::Key_F11) {
                toggleFullScreen();
                return true;
            }
            keyPressEvent(key);
            return key->isAccepted();
        }
    }
    return FileViewer::eventFilter(watched, event);
}

void MediaViewer::keyPressEvent(QKeyEvent *event)
{
    event->accept();
    switch (event->key()) {
    case Qt::Key_Space:
    case Qt::Key_K:
        togglePlay();
        return;
    case Qt::Key_Left:
        seekBy(-5000);
        return;
    case Qt::Key_Right:
        seekBy(5000);
        return;
    case Qt::Key_Up:
        setVolumePercent(m_volume->value() + 5);
        return;
    case Qt::Key_Down:
        setVolumePercent(m_volume->value() - 5);
        return;
    case Qt::Key_M:
        toggleMute();
        return;
    case Qt::Key_L:
        m_loopButton->toggle();
        return;
    case Qt::Key_Home:
        m_player->setPosition(0);
        return;
    case Qt::Key_F:
    case Qt::Key_F11:
        if (m_video) {
            toggleFullScreen();
            return;
        }
        break;
    default:
        break;
    }
    event->ignore();
    FileViewer::keyPressEvent(event);
}
