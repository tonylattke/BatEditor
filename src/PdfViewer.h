#pragma once

#include "FileViewer.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPdfDocument;
class QPdfSearchModel;
class QPdfView;
class QSpinBox;
class QTimer;
class QToolButton;

// Visor de PDF (Qt PDF): páginas seguidas, zoom (ajustar al ancho, página completa, Ctrl+rueda),
// ir a una página, buscar texto (Ctrl+F, Enter/Shift+Enter), copiar el texto de la página o de
// todo el documento y PDF protegidos con contraseña.
class PdfViewer : public FileViewer
{
    Q_OBJECT
public:
    explicit PdfViewer(QWidget *parent = nullptr);

    bool load(const QString &path, QString *error) override;
    bool focusFind() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    void goToPage(int page);
    void applyZoomChoice(int index);
    void setCustomZoom(qreal factor);
    void updatePageControls();
    void updateSummary();
    void copyText(bool wholeDocument);
    void showContextMenu(const QPoint &globalPos);
    void searchNext(bool backwards);
    void updateSearchCount();

    QPdfDocument *m_document;
    QPdfView *m_view;
    QPdfSearchModel *m_search = nullptr;
    QToolButton *m_prevButton;
    QToolButton *m_nextButton;
    QSpinBox *m_page;
    QLabel *m_pageCount;
    QComboBox *m_zoom;
    QLineEdit *m_searchEdit;
    QLabel *m_searchCount;
    QTimer *m_searchTimer;
    QLabel *m_message;
    QString m_path;
    int m_searchIndex = -1;
};
