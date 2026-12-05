#pragma once

#include <QWidget>

// Visor de solo lectura para archivos que no son texto: imágenes, vídeo, audio, PDF y modelos 3D.
// EditorTab lo muestra en lugar del editor; el archivo nunca se modifica.
class FileViewer : public QWidget
{
    Q_OBJECT
public:
    enum class Kind { None, Image, Video, Audio, Pdf, Model };

    // Qué visor corresponde a un archivo: por la extensión y, si no tiene, por el contenido
    static Kind kindFor(const QString &path);
    // Siempre devuelve un visor; si esta compilación no incluye el módulo necesario, uno que lo explica
    static FileViewer *create(Kind kind, QWidget *parent);
    static bool isAvailable(Kind kind);

    explicit FileViewer(QWidget *parent = nullptr);

    // Carga (o recarga) el archivo. Los errores se muestran dentro del propio visor.
    virtual bool load(const QString &path, QString *error) = 0;
    // Texto para la barra de estado (dimensiones, duración, páginas…)
    QString summary() const { return m_summary; }
    // Ctrl+F: los visores con búsqueda (PDF) muestran su campo y devuelven true
    virtual bool focusFind() { return false; }

Q_SIGNALS:
    void summaryChanged();

protected:
    void setSummary(const QString &summary);
    static QString formatFileSize(qint64 bytes);
    static QString formatDuration(qint64 ms);
    // Hoja de estilo común de las barras de herramientas de los visores
    static QString toolbarStyle();

private:
    QString m_summary;
};
