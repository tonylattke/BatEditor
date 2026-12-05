#pragma once

#include "FindInFiles.h"

#include <QDateTime>
#include <QWidget>

struct LanguageDefinition;
struct FoldSyntax;

class CodeEditor;
class CsvModel;
class FileViewer;
class FindBar;
class ImageViewer;
class QComboBox;
class QFrame;
class QLineEdit;
class QStackedWidget;
class QSyntaxHighlighter;
class QTableView;
class QTextBrowser;
class QTimer;
class QToolButton;
class SyntaxHighlighter;

// Una pestaña del área central: un archivo (o una vista de diff) + su barra de búsqueda.
class EditorTab : public QWidget
{
    Q_OBJECT
public:
    enum class Kind { File, Diff, FindResults };

    explicit EditorTab(Kind kind = Kind::File, QWidget *parent = nullptr);

    CodeEditor *editor() const { return m_editor; }
    FindBar *findBar() const { return m_findBar; }
    Kind kind() const { return m_kind; }

    // Archivos
    bool load(const QString &path, QString *error);
    bool save(QString *error);
    bool saveAs(const QString &path, QString *error);
    QString filePath() const { return m_path; }
    void setFilePath(const QString &path);   // el archivo se renombró/movió fuera del editor
    bool isUntitled() const { return m_path.isEmpty(); }
    // Imágenes, vídeo, audio, PDF y modelos 3D: se muestran en un visor de solo lectura
    // en lugar del editor de texto (el archivo nunca se modifica)
    static bool isViewerFile(const QString &path);
    bool isViewer() const { return m_viewer != nullptr; }
    FileViewer *viewer() const { return m_viewer; }
    bool isModified() const;

    // Cambios hechos fuera del editor
    enum class DiskState { Unchanged, Changed, Missing };
    DiskState diskState() const;            // respecto a lo último que se leyó o guardó
    bool reloadFromDisk(QString *error);    // conserva cursor, scroll y deshacer
    QString displayName() const;
    QString languageName() const;
    // Lenguaje elegido a mano (barra de estado); vacío = según el nombre del archivo
    void setLanguageOverride(const QString &name);
    QString languageOverride() const { return m_languageOverride; }

    // Vista de solo lectura sobre el archivo: JSON/XML formateado, Markdown renderizado o CSV en tabla.
    // Se alterna con el botón flotante de la esquina superior derecha; el archivo no cambia.
    bool isPreviewing() const { return m_previewing; }
    void setPreviewing(bool previewing);
    void setUntitledIndex(int index) { m_untitledIndex = index; }
    int untitledIndex() const { return m_untitledIndex; }

    // Diff
    void setDiff(const QString &title, const QString &diffText);

    // Resultados de "Buscar en archivos"
    void setFindResults(const FindInFiles::Document &document);
    FindInFiles::Document findResultsDocument() const { return m_results; }
    QList<FindInFiles::Location> matchLocations() const;   // en orden, para F4 / Shift+F4
    int matchIndexAtCursor() const;                        // coincidencia en la línea actual o -1
    void revealMatch(int index);                           // mueve el cursor a esa coincidencia

Q_SIGNALS:
    void titleChanged();
    void viewerStatusChanged();   // el visor cambió el texto de la barra de estado
    void locationActivated(const FindInFiles::Location &location);  // doble clic / Enter en un resultado

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    enum class PreviewKind { None, Json, Markdown, Xml, Csv, Svg };
    void rememberViewerDisk();
    PreviewKind previewKind() const;
    void updatePreviewButton();
    void positionPreviewButton();
    void refreshPreview();
    void createCsvView();
    QString csvSeparator() const;
    void applyLanguage(const QString &firstLine);   // la primera línea sirve para el shebang
    void applyLanguage();
    static QString autoPairsFor(const LanguageDefinition &lang);
    static FoldSyntax foldSyntaxFor(const LanguageDefinition &lang);
    static bool readText(const QString &path, QString *text, QByteArray *bytes, QString *error);
    void rememberDisk(const QByteArray &bytes);

    Kind m_kind;
    CodeEditor *m_editor;
    FindBar *m_findBar;
    QSyntaxHighlighter *m_highlighter = nullptr;
    QString m_path;
    QString m_diffTitle;
    QString m_languageOverride;
    QStackedWidget *m_pages = nullptr;
    QToolButton *m_previewButton = nullptr;
    CodeEditor *m_formattedView = nullptr;   // JSON / XML; se crean al usarse por primera vez
    SyntaxHighlighter *m_formattedHighlighter = nullptr;
    QTextBrowser *m_markdownView = nullptr;
    QTableView *m_csvView = nullptr;
    FileViewer *m_viewer = nullptr;
    ImageViewer *m_svgView = nullptr;        // vista previa de los SVG
    CsvModel *m_csvModel = nullptr;
    QFrame *m_csvOptions = nullptr;          // selector del separador, junto al botón
    QComboBox *m_csvSeparator = nullptr;
    QLineEdit *m_csvCustom = nullptr;
    QString m_csvLayoutKey;                  // separador + columnas: si cambia, se reajustan los anchos
    QTimer *m_previewTimer = nullptr;        // agrupa los cambios mientras se previsualiza
    bool m_previewing = false;
    FindInFiles::Document m_results;
    bool m_crlf = false;
    int m_untitledIndex = 1;
    // Huella de la versión en disco: tamaño y fecha para descartar rápido, hash para confirmar
    QByteArray m_diskHash;
    qint64 m_diskSize = -1;
    QDateTime m_diskModified;
};
