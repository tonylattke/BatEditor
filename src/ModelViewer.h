#pragma once

#include "FbxLoader.h"

#include <QOpenGLBuffer>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QVector3D>

class QLabel;
class QToolButton;

// Visor 3D de archivos FBX: cámara orbital que encuadra el objeto al abrirlo.
//  · Arrastrar con el botón izquierdo: girar alrededor del objeto
//  · Botón derecho o central: desplazar · Rueda: acercar/alejar · F o doble clic: encuadrar
class ModelViewer : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT
public:
    explicit ModelViewer(QWidget *parent = nullptr);
    ~ModelViewer() override;

    bool loadFile(const QString &path, QString *error);
    void frameScene();

protected:
    void initializeGL() override;
    void resizeGL(int w, int h) override;
    void paintGL() override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    struct DrawRange {
        int first = 0;
        int count = 0;
        QVector3D color;
    };

    void cleanupGL();
    void uploadScene();
    void buildGrid();
    void updateOverlay();
    void positionOverlay();
    QVector3D eyePosition() const;

    Fbx::Scene m_scene;
    QString m_fileName;
    QString m_error;
    bool m_glReady = false;
    bool m_autoFrame = true;

    QOpenGLShaderProgram m_program;
    QOpenGLBuffer m_meshBuffer;
    QOpenGLBuffer m_gridBuffer;
    QList<DrawRange> m_ranges;
    int m_gridVertices = 0;

    QVector3D m_target;
    float m_yaw = 35.0f;      // grados
    float m_pitch = 22.0f;
    float m_distance = 5.0f;
    float m_radius = 1.0f;
    QPoint m_lastMouse;
    Qt::MouseButton m_dragButton = Qt::NoButton;

    QLabel *m_info = nullptr;
    QLabel *m_hint = nullptr;
    QToolButton *m_frameButton = nullptr;
};
