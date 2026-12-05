#pragma once

#include "FbxLoader.h"

#include <QElapsedTimer>
#include <QHash>
#include <QOpenGLBuffer>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QSet>
#include <QVector3D>

class QImage;
class QLabel;
class QOpenGLTexture;
class QTimer;
class QToolButton;

// Visor 3D de archivos FBX con los controles de cámara del viewport de Unreal Engine:
//  · Botón derecho + arrastrar: mirar · Botón derecho + WASD: volar (Q/E bajar/subir,
//    rueda: velocidad) · Botón izquierdo + arrastrar: avanzar/girar · Central o izq.+der.: desplazar
//  · Rueda: avanzar/retroceder · Alt + izq./der./central: orbitar/acercar/desplazar · F: encuadrar
// Botones para ver los materiales del modelo (color y textura difusa) y el modo wireframe.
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
    void paintGL() override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    struct DrawRange {
        int first = 0;        // vértices
        int count = 0;
        int material = -1;
        QVector3D plainColor; // color sin materiales
    };

    void cleanupGL();
    void uploadScene();
    void uploadTextures();
    void buildWireframe();
    void buildGrid();
    void updateOverlay();
    void positionOverlay();
    void flyStep();
    void updateFlyTimer();
    QVector3D forward() const;
    QVector3D right() const;
    QVector3D sceneCenter() const;
    float pixelSize() const;   // tamaño de un píxel a la distancia de órbita
    QImage textureImage(const Fbx::Material &material) const;

    Fbx::Scene m_scene;
    QString m_path;
    QString m_fileName;
    QString m_error;
    bool m_glReady = false;
    bool m_autoFrame = true;
    bool m_showMaterials = true;
    bool m_wireframe = false;

    QOpenGLShaderProgram m_program;
    QOpenGLBuffer m_meshBuffer;
    QOpenGLBuffer m_wireBuffer;
    QOpenGLBuffer m_gridBuffer;
    QList<DrawRange> m_ranges;
    QList<DrawRange> m_wireRanges;
    bool m_wireBuilt = false;
    int m_gridVertices = 0;
    QHash<int, QOpenGLTexture *> m_textures;   // material → textura difusa
    int m_texturesFound = 0;

    // Cámara libre, como en Unreal: posición + guiñada/cabeceo (grados)
    QVector3D m_camera;
    float m_yaw = 0.0f;
    float m_pitch = 0.0f;
    float m_orbitDistance = 1.0f;   // Alt+arrastrar orbita alrededor del punto a esta distancia delante
    float m_radius = 1.0f;
    float m_speed = 1.0f;       // unidades por segundo al volar

    QPoint m_lastMouse;
    Qt::MouseButtons m_buttons;
    bool m_altDrag = false;
    QSet<int> m_keys;
    QTimer *m_flyTimer = nullptr;
    QElapsedTimer m_flyClock;

    QLabel *m_info = nullptr;
    QLabel *m_hint = nullptr;
    QWidget *m_toolbar = nullptr;
    QToolButton *m_materialsButton = nullptr;
    QToolButton *m_wireButton = nullptr;
    QToolButton *m_frameButton = nullptr;
};
