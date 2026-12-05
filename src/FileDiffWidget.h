#pragma once

#include "GitRepository.h"

#include <QPlainTextEdit>
#include <QWidget>

class QHBoxLayout;
class QToolButton;
class QVBoxLayout;

// Vista de solo lectura de un diff: altura ajustada al contenido para que
// el desplazamiento lo haga el panel que la contiene. A la izquierda, los números de línea
// del archivo antes y después del cambio (sacados de las cabeceras @@).
class DiffTextView : public QPlainTextEdit
{
    Q_OBJECT
public:
    explicit DiffTextView(QWidget *parent = nullptr);
    void setDiffText(const QString &text);
    void paintLineNumbers(QPaintEvent *event);   // la llama el margen de números

protected:
    void wheelEvent(QWheelEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;

private:
    void fitHeight();
    void computeLineNumbers();
    int numberColumnWidth() const;
    QWidget *m_lineNumbers = nullptr;
    QList<QPair<int, int>> m_numbers;   // por línea: (antes, después); 0 = no aplica
    int m_digits = 1;
    QString selectedCode() const;   // la selección sin las marcas +/-/espacio ni las cabeceras @@
};

// Un archivo cambiado: cabecera (plegable) con estado, ruta, estadísticas y acciones + su diff.
class FileDiffWidget : public QWidget
{
    Q_OBJECT
public:
    // Qué botones mostrar en cada bloque @@ del diff
    enum class HunkActions { None, Unstaged, Staged };

    explicit FileDiffWidget(const GitRepository::FileChange &change, QWidget *parent = nullptr,
                            HunkActions hunkActions = HunkActions::None);

    QToolButton *addAction(const QString &text, const QString &toolTip);
    // De dónde sacar las dos versiones del archivo para compararlas con los visores
    // (imágenes, vídeo, audio, PDF, FBX…). rev: commit ("HEAD", SHA), "" = índice,
    // kWorkTree = el archivo en disco; una rev nula = esa versión no existe.
    static const QString kWorkTree;
    void setVersions(const QString &workdir, const QString &oldRev, const QString &newRev);
    void setExpanded(bool expanded);
    bool isExpanded() const { return m_expanded; }
    const GitRepository::FileChange &change() const { return m_change; }

Q_SIGNALS:
    void contextMenuRequested(const QPoint &globalPos);   // clic derecho en la cabecera
    void hunkStageRequested(int index);
    void hunkDiscardRequested(int index);
    void hunkUnstageRequested(int index);

protected:
    void showEvent(QShowEvent *e) override;

private:
    void buildBody();   // el diff se crea al mostrarse desplegado por primera vez
    QWidget *makeHunkBlock(const QString &hunkText, int index);
    GitRepository::FileChange m_change;
    HunkActions m_hunkActions = HunkActions::None;
    QToolButton *m_toggle;
    QHBoxLayout *m_actions;
    QVBoxLayout *m_layout;
    QWidget *m_body = nullptr;
    bool m_expanded = false;
    QString m_workdir;
    QString m_oldRev;
    QString m_newRev;
    bool m_hasVersions = false;
};

QColor colorForChangeCode(QChar code);
QString describeChangeCode(QChar code);
