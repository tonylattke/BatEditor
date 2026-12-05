#include "FileViewer.h"

#include "ImageViewer.h"
#include "ModelViewer.h"
#include "Theme.h"

#ifdef BATCODE_HAS_MULTIMEDIA
#include "MediaViewer.h"
#endif
#ifdef BATCODE_HAS_PDF
#include "PdfViewer.h"
#endif

#include <QFileInfo>
#include <QImageReader>
#include <QLabel>
#include <QLocale>
#include <QMimeDatabase>
#include <QSet>
#include <QVBoxLayout>

namespace {

// ".ts" no está: es TypeScript mucho más a menudo que vídeo MPEG-TS
const QSet<QString> &videoSuffixes()
{
    static const QSet<QString> s = {
        QStringLiteral("mp4"), QStringLiteral("m4v"), QStringLiteral("mkv"), QStringLiteral("webm"),
        QStringLiteral("mov"), QStringLiteral("avi"), QStringLiteral("wmv"), QStringLiteral("flv"),
        QStringLiteral("f4v"), QStringLiteral("mpg"), QStringLiteral("mpeg"), QStringLiteral("m2v"),
        QStringLiteral("mts"), QStringLiteral("m2ts"), QStringLiteral("3gp"), QStringLiteral("3g2"),
        QStringLiteral("ogv"), QStringLiteral("vob"), QStringLiteral("asf"), QStringLiteral("divx"),
    };
    return s;
}

const QSet<QString> &audioSuffixes()
{
    static const QSet<QString> s = {
        QStringLiteral("mp3"), QStringLiteral("m4a"), QStringLiteral("m4b"), QStringLiteral("aac"),
        QStringLiteral("wav"), QStringLiteral("wave"), QStringLiteral("opus"), QStringLiteral("ogg"),
        QStringLiteral("oga"), QStringLiteral("flac"), QStringLiteral("wma"), QStringLiteral("aif"),
        QStringLiteral("aiff"), QStringLiteral("aifc"), QStringLiteral("mka"), QStringLiteral("ac3"),
        QStringLiteral("eac3"), QStringLiteral("dts"), QStringLiteral("amr"), QStringLiteral("ape"),
        QStringLiteral("wv"), QStringLiteral("caf"), QStringLiteral("mp2"), QStringLiteral("spx"),
    };
    return s;
}

const QSet<QString> &imageSuffixes()
{
    static const QSet<QString> s = [] {
        QSet<QString> set = {
            QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("jpe"),
            QStringLiteral("jfif"), QStringLiteral("bmp"), QStringLiteral("dib"), QStringLiteral("gif"),
            QStringLiteral("webp"), QStringLiteral("svgz"), QStringLiteral("ico"), QStringLiteral("cur"),
            QStringLiteral("tif"), QStringLiteral("tiff"), QStringLiteral("tga"), QStringLiteral("icns"),
            QStringLiteral("wbmp"), QStringLiteral("ppm"), QStringLiteral("pgm"), QStringLiteral("pbm"),
            QStringLiteral("pnm"), QStringLiteral("xbm"), QStringLiteral("xpm"), QStringLiteral("dds"),
            QStringLiteral("hdr"), QStringLiteral("exr"), QStringLiteral("psd"), QStringLiteral("psb"),
        };
        // Lo que añadan los plugins instalados (heic, avif, jxl…)
        for (const QByteArray &format : QImageReader::supportedImageFormats())
            set.insert(QString::fromLatin1(format).toLower());
        set.remove(QStringLiteral("svg"));   // SVG es texto: se edita y tiene vista previa
        return set;
    }();
    return s;
}

// Visor de reserva cuando falta un módulo de Qt en esta compilación
class UnavailableViewer : public FileViewer
{
public:
    UnavailableViewer(const QString &message, QWidget *parent) : FileViewer(parent)
    {
        auto *label = new QLabel(message, this);
        label->setAlignment(Qt::AlignCenter);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QPalette p = label->palette();
        p.setColor(QPalette::WindowText, Theme::colors().muted);
        label->setPalette(p);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(40, 40, 40, 40);
        layout->addWidget(label);
    }
    bool load(const QString &path, QString *) override
    {
        setSummary(QFileInfo(path).fileName());
        return true;
    }
};

// El visor FBX (QOpenGLWidget) dentro del marco común
class ModelFileViewer : public FileViewer
{
public:
    explicit ModelFileViewer(QWidget *parent) : FileViewer(parent), m_view(new ModelViewer(this))
    {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(m_view);
        setFocusProxy(m_view);
    }
    bool load(const QString &path, QString *error) override
    {
        const bool ok = m_view->loadFile(path, error);
        setSummary(tr("Modelo 3D · %1").arg(formatFileSize(QFileInfo(path).size())));
        return ok;
    }

private:
    ModelViewer *m_view;
};

} // namespace

FileViewer::FileViewer(QWidget *parent)
    : QWidget(parent)
{
}

FileViewer::Kind FileViewer::kindFor(const QString &path)
{
    const QFileInfo info(path);
    const QString suffix = info.suffix().toLower();
    if (suffix == QLatin1String("fbx"))
        return Kind::Model;
    if (suffix == QLatin1String("pdf"))
        return Kind::Pdf;
    if (videoSuffixes().contains(suffix))
        return Kind::Video;
    if (audioSuffixes().contains(suffix))
        return Kind::Audio;
    if (imageSuffixes().contains(suffix))
        return Kind::Image;
    if (suffix.isEmpty() && info.isFile()) {
        // Sin extensión: se mira el contenido
        const QString mime = QMimeDatabase().mimeTypeForFile(path, QMimeDatabase::MatchContent).name();
        if (mime == QLatin1String("application/pdf"))
            return Kind::Pdf;
        if (mime.startsWith(QLatin1String("video/")))
            return Kind::Video;
        if (mime.startsWith(QLatin1String("audio/")))
            return Kind::Audio;
        if (mime.startsWith(QLatin1String("image/")) && mime != QLatin1String("image/svg+xml"))
            return Kind::Image;
    }
    return Kind::None;
}

bool FileViewer::isAvailable(Kind kind)
{
    switch (kind) {
    case Kind::Video:
    case Kind::Audio:
#ifdef BATCODE_HAS_MULTIMEDIA
        return true;
#else
        return false;
#endif
    case Kind::Pdf:
#ifdef BATCODE_HAS_PDF
        return true;
#else
        return false;
#endif
    default:
        return kind != Kind::None;
    }
}

FileViewer *FileViewer::create(Kind kind, QWidget *parent)
{
    switch (kind) {
    case Kind::Image:
        return new ImageViewer(parent);
    case Kind::Model:
        return new ModelFileViewer(parent);
    case Kind::Video:
    case Kind::Audio:
#ifdef BATCODE_HAS_MULTIMEDIA
        return new MediaViewer(kind == Kind::Video, parent);
#else
        return new UnavailableViewer(tr("Esta compilación de BatCode no incluye Qt Multimedia, así que no puede "
                                        "reproducir vídeo ni audio.\n\nEjecuta build.bat: instala el módulo y "
                                        "vuelve a compilar."),
                                     parent);
#endif
    case Kind::Pdf:
#ifdef BATCODE_HAS_PDF
        return new PdfViewer(parent);
#else
        return new UnavailableViewer(tr("Esta compilación de BatCode no incluye Qt PDF, así que no puede "
                                        "mostrar documentos PDF.\n\nEjecuta build.bat: instala el módulo y "
                                        "vuelve a compilar."),
                                     parent);
#endif
    case Kind::None:
        break;
    }
    return new UnavailableViewer(tr("No hay visor para este archivo."), parent);
}

void FileViewer::setSummary(const QString &summary)
{
    if (summary == m_summary)
        return;
    m_summary = summary;
    Q_EMIT summaryChanged();
}

QString FileViewer::formatFileSize(qint64 bytes)
{
    return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

QString FileViewer::formatDuration(qint64 ms)
{
    if (ms < 0)
        ms = 0;
    const qint64 total = ms / 1000;
    const qint64 h = total / 3600, m = (total / 60) % 60, s = total % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m).arg(s, 2, 10, QLatin1Char('0'));
}

QString FileViewer::toolbarStyle()
{
    const Theme::Colors &c = Theme::colors();
    return QStringLiteral(
               "QWidget#viewerToolbar { background: %1; border-bottom: 1px solid %2; }"
               "QWidget#viewerToolbar QToolButton { color: %3; background: transparent; border: 1px solid transparent;"
               " border-radius: 4px; padding: 3px 8px; }"
               "QWidget#viewerToolbar QToolButton:hover { border-color: %2; background: %4; }"
               "QWidget#viewerToolbar QToolButton:checked { background: %5; color: %6; border-color: %5; }"
               "QWidget#viewerToolbar QToolButton:disabled { color: %7; }"
               "QWidget#viewerToolbar QLabel { color: %3; }")
        .arg(c.panel.name(), c.border.name(), c.foreground.name(), c.currentLine.name(), c.accent.name(),
             c.background.name(), c.muted.name());
}
