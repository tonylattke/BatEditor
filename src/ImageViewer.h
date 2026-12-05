#pragma once

#include "FileViewer.h"

#include <QBuffer>
#include <QImage>
#include <QList>
#include <QPointer>

class ImageCanvas;
class QLabel;
class QMovie;
class QToolButton;

// Visor de imágenes: ajustar a la ventana / 100 %, zoom con la rueda hacia el cursor,
// arrastrar para desplazar, fondo de cuadros para la transparencia, píxeles nítidos al ampliar,
// animaciones (GIF/WebP), archivos con varias imágenes (ICO/TIFF) y SVG vectorial.
// Además de lo que abre Qt, lee DDS, TGA, HDR, EXR y PSD con decodificadores propios.
class ImageViewer : public FileViewer
{
    Q_OBJECT
public:
    explicit ImageViewer(QWidget *parent = nullptr);
    ~ImageViewer() override;

    bool load(const QString &path, QString *error) override;
    // Vista previa de un SVG que se está editando (el texto del editor, sin guardar)
    bool loadData(const QByteArray &data, const QString &suffix, const QString &name, QString *error);

protected:
    void keyPressEvent(QKeyEvent *event) override;

private:
    bool loadBytes(const QByteArray &bytes, const QString &suffix, QString *error);
    void showFrame(int index);
    void updateToolbar();
    void updateInfo();
    void showPixel(const QPoint &imagePos);
    void showError(const QString &message);

    ImageCanvas *m_canvas;
    QWidget *m_toolbar;
    QToolButton *m_fitButton;
    QToolButton *m_actualButton;
    QToolButton *m_zoomOutButton;
    QToolButton *m_zoomInButton;
    QLabel *m_zoomLabel;
    QToolButton *m_prevButton;
    QToolButton *m_nextButton;
    QLabel *m_frameLabel;
    QToolButton *m_playButton;
    QLabel *m_infoLabel;
    QLabel *m_pixelLabel;

    QString m_name;
    qint64 m_fileSize = 0;
    QString m_formatName;
    QList<QImage> m_frames;    // varias imágenes (ICO, TIFF)
    int m_frame = 0;
    QByteArray m_movieData;    // la animación lee de aquí mientras se reproduce
    QBuffer m_movieBuffer;
    QPointer<QMovie> m_movie;
    bool m_vector = false;
    bool m_highDynamicRange = false;
    QString m_error;
};
