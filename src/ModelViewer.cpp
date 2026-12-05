#include "ModelViewer.h"

#include "Theme.h"

#include <QFile>
#include <QFileInfo>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMatrix4x4>
#include <QMouseEvent>
#include <QToolButton>
#include <QWheelEvent>

#include <cmath>
#include <cstring>

namespace {

constexpr float kFov = 45.0f;   // grados, vertical
constexpr float kPi = 3.14159265358979f;

// Sin "#version": Qt adapta los calificadores de precisión a OpenGL de escritorio o ES
const char *kVertexShader = R"(
attribute highp vec3 aPos;
attribute highp vec3 aNormal;
uniform highp mat4 uMvp;
varying highp vec3 vNormal;
void main()
{
    vNormal = aNormal;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char *kFragmentShader = R"(
varying highp vec3 vNormal;
uniform highp vec3 uLightDir;
uniform highp vec3 uColor;
uniform highp float uLit;
void main()
{
    highp vec3 n = normalize(vNormal);
    highp float key = abs(dot(n, uLightDir));          // luz desde la cámara, por las dos caras
    highp float sky = 0.5 + 0.5 * n.y;                 // relleno suave desde arriba
    highp vec3 shaded = uColor * (0.16 + 0.66 * key + 0.22 * sky);
    gl_FragColor = vec4(mix(uColor, shaded, uLit), 1.0);
}
)";

QVector3D meshColor(int index)
{
    // Grises azulados con un ligero cambio de tono por malla, para distinguirlas
    static const QVector3D palette[] = {
        {0.74f, 0.77f, 0.82f}, {0.80f, 0.74f, 0.66f}, {0.68f, 0.79f, 0.72f},
        {0.78f, 0.70f, 0.78f}, {0.70f, 0.76f, 0.86f}, {0.82f, 0.80f, 0.68f},
    };
    return palette[index % int(sizeof(palette) / sizeof(palette[0]))];
}

QString overlayStyle()
{
    const Theme::Colors &c = Theme::colors();
    return QStringLiteral("background: rgba(%1, %2, %3, 200); color: %4; border: 1px solid %5;"
                          " border-radius: 4px; padding: 4px 8px;")
        .arg(c.panel.red())
        .arg(c.panel.green())
        .arg(c.panel.blue())
        .arg(c.foreground.name(), c.border.name());
}

} // namespace

ModelViewer::ModelViewer(QWidget *parent)
    : QOpenGLWidget(parent)
    , m_meshBuffer(QOpenGLBuffer::VertexBuffer)
    , m_gridBuffer(QOpenGLBuffer::VertexBuffer)
{
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(120, 120);

    m_info = new QLabel(this);
    m_info->setStyleSheet(overlayStyle());
    m_info->setAttribute(Qt::WA_TransparentForMouseEvents);

    m_hint = new QLabel(tr("Izquierdo: girar · Derecho/central: mover · Rueda: zoom · F: encuadrar"), this);
    m_hint->setStyleSheet(overlayStyle() + QStringLiteral("color: %1;").arg(Theme::colors().muted.name()));
    m_hint->setAttribute(Qt::WA_TransparentForMouseEvents);

    m_frameButton = new QToolButton(this);
    m_frameButton->setObjectName(QStringLiteral("previewToggle"));
    m_frameButton->setText(tr("Encuadrar"));
    m_frameButton->setToolTip(tr("Centrar la cámara en el objeto (F)"));
    m_frameButton->setCursor(Qt::PointingHandCursor);
    connect(m_frameButton, &QToolButton::clicked, this, [this] {
        frameScene();
        setFocus();
    });
    updateOverlay();
}

ModelViewer::~ModelViewer()
{
    cleanupGL();
}

// El contexto se destruye al cerrar la pestaña o al llevarla a otra ventana (allí se crea otro
// y se vuelve a llamar a initializeGL)
void ModelViewer::cleanupGL()
{
    if (!m_glReady)
        return;
    makeCurrent();
    m_meshBuffer.destroy();
    m_gridBuffer.destroy();
    m_program.removeAllShaders();
    m_glReady = false;
    doneCurrent();
}

bool ModelViewer::loadFile(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    const QByteArray data = file.readAll();
    const std::vector<unsigned char> bytes(data.begin(), data.end());
    m_fileName = QFileInfo(path).fileName();

    // Arrays comprimidos con zlib: qUncompress espera delante el tamaño final (4 bytes, big-endian)
    const Fbx::Inflate inflate = [](const unsigned char *src, std::size_t srcLen, unsigned char *dst,
                                    std::size_t dstLen) {
        if (dstLen > 0x7fffffffu || srcLen > 0x7fffffffu)
            return false;
        QByteArray input;
        input.resize(qsizetype(srcLen + 4));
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

    Fbx::Scene scene;
    std::string message;
    const bool ok = Fbx::load(bytes, inflate, &scene, &message);
    m_scene = std::move(scene);
    m_error = ok ? QString() : QString::fromStdString(message);
    if (!ok && error)
        *error = m_error;

    m_autoFrame = true;
    frameScene();
    if (m_glReady) {
        makeCurrent();
        uploadScene();
        doneCurrent();
    }
    updateOverlay();
    update();
    return ok;
}

void ModelViewer::frameScene()
{
    const QVector3D min(m_scene.min[0], m_scene.min[1], m_scene.min[2]);
    const QVector3D max(m_scene.max[0], m_scene.max[1], m_scene.max[2]);
    m_target = (min + max) * 0.5f;
    m_radius = qMax((max - min).length() * 0.5f, 1e-3f);
    // Distancia para que la esfera que envuelve el objeto quepa en el campo de visión
    const float aspect = height() > 0 ? float(width()) / float(height()) : 1.0f;
    const float halfV = kFov * 0.5f * kPi / 180.0f;
    const float halfH = std::atan(std::tan(halfV) * aspect);
    m_distance = m_radius / std::sin(qMin(halfV, halfH)) * 1.08f;
    m_yaw = 35.0f;
    m_pitch = 22.0f;
    if (m_glReady)
        buildGrid();
    update();
}

void ModelViewer::initializeGL()
{
    initializeOpenGLFunctions();
    connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, &ModelViewer::cleanupGL);
    m_program.addShaderFromSourceCode(QOpenGLShader::Vertex, kVertexShader);
    m_program.addShaderFromSourceCode(QOpenGLShader::Fragment, kFragmentShader);
    m_program.bindAttributeLocation("aPos", 0);
    m_program.bindAttributeLocation("aNormal", 1);
    if (!m_program.link())
        m_error = tr("No se pudo preparar OpenGL: %1").arg(m_program.log());
    m_meshBuffer.create();
    m_gridBuffer.create();
    m_glReady = true;
    uploadScene();
    buildGrid();
    updateOverlay();
}

void ModelViewer::uploadScene()
{
    m_ranges.clear();
    std::size_t total = 0;
    for (const Fbx::Mesh &mesh : m_scene.meshes)
        total += mesh.vertices.size();
    m_meshBuffer.bind();
    if (total == 0 || total * sizeof(float) > 0x7fffffffu) {
        m_meshBuffer.allocate(0);
        m_meshBuffer.release();
        return;
    }
    m_meshBuffer.allocate(int(total * sizeof(float)));
    int offset = 0;   // en floats
    for (int i = 0; i < int(m_scene.meshes.size()); ++i) {
        const std::vector<float> &v = m_scene.meshes[std::size_t(i)].vertices;
        m_meshBuffer.write(int(offset * sizeof(float)), v.data(), int(v.size() * sizeof(float)));
        m_ranges.append({offset / 6, int(v.size() / 6), meshColor(i)});
        offset += int(v.size());
    }
    m_meshBuffer.release();
}

void ModelViewer::buildGrid()
{
    // Rejilla en el suelo del objeto con un paso "redondo" (1, 2 o 5 × 10^n)
    const float extent = m_radius * 2.5f;
    const float raw = extent / 10.0f;
    const float magnitude = std::pow(10.0f, std::floor(std::log10(raw)));
    float step = magnitude;
    if (raw / magnitude > 5.0f)
        step = magnitude * 5.0f;
    else if (raw / magnitude > 2.0f)
        step = magnitude * 2.0f;
    const int lines = qBound(2, int(std::ceil(extent / step)), 200);
    const float y = m_scene.meshes.empty() ? 0.0f : m_scene.min[1];
    const float cx = std::round(m_target.x() / step) * step;
    const float cz = std::round(m_target.z() / step) * step;

    QList<float> data;
    data.reserve((2 * lines + 1) * 2 * 2 * 6);
    auto vertex = [&data, y](float x, float z) {
        data << x << y << z << 0.0f << 1.0f << 0.0f;
    };
    for (int i = -lines; i <= lines; ++i) {
        const float o = float(i) * step;
        vertex(cx + o, cz - lines * step);
        vertex(cx + o, cz + lines * step);
        vertex(cx - lines * step, cz + o);
        vertex(cx + lines * step, cz + o);
    }
    m_gridVertices = int(data.size() / 6);
    m_gridBuffer.bind();
    m_gridBuffer.allocate(data.constData(), int(data.size() * sizeof(float)));
    m_gridBuffer.release();
}

void ModelViewer::resizeGL(int, int)
{
}

QVector3D ModelViewer::eyePosition() const
{
    const float yaw = m_yaw * kPi / 180.0f;
    const float pitch = m_pitch * kPi / 180.0f;
    const QVector3D dir(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
    return m_target + dir * m_distance;
}

void ModelViewer::paintGL()
{
    const QColor bg = Theme::colors().backgroundAlt;
    glClearColor(float(bg.redF()), float(bg.greenF()), float(bg.blueF()), 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (!m_program.isLinked())
        return;

    glEnable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);

    const QVector3D eye = eyePosition();
    QMatrix4x4 projection;
    const float aspect = height() > 0 ? float(width()) / float(height()) : 1.0f;
    const float nearPlane = qMax(m_distance - m_radius * 3.0f, m_distance * 0.002f);
    const float farPlane = m_distance + m_radius * 6.0f;
    projection.perspective(kFov, aspect, nearPlane, farPlane);
    QMatrix4x4 view;
    view.lookAt(eye, m_target, QVector3D(0, 1, 0));

    m_program.bind();
    m_program.setUniformValue("uMvp", projection * view);
    QVector3D light = (eye - m_target).normalized() + QVector3D(0.0f, 0.35f, 0.0f);
    m_program.setUniformValue("uLightDir", light.normalized());
    m_program.enableAttributeArray(0);
    m_program.enableAttributeArray(1);

    // Rejilla
    if (m_gridVertices > 0) {
        const QColor grid = Theme::colors().border;
        m_gridBuffer.bind();
        m_program.setAttributeBuffer(0, GL_FLOAT, 0, 3, int(6 * sizeof(float)));
        m_program.setAttributeBuffer(1, GL_FLOAT, int(3 * sizeof(float)), 3, int(6 * sizeof(float)));
        m_program.setUniformValue("uLit", 0.0f);
        m_program.setUniformValue("uColor", QVector3D(float(grid.redF()), float(grid.greenF()), float(grid.blueF())));
        glDrawArrays(GL_LINES, 0, m_gridVertices);
        m_gridBuffer.release();
    }

    // Mallas
    if (!m_ranges.isEmpty()) {
        m_meshBuffer.bind();
        m_program.setAttributeBuffer(0, GL_FLOAT, 0, 3, int(6 * sizeof(float)));
        m_program.setAttributeBuffer(1, GL_FLOAT, int(3 * sizeof(float)), 3, int(6 * sizeof(float)));
        m_program.setUniformValue("uLit", 1.0f);
        for (const DrawRange &r : std::as_const(m_ranges)) {
            m_program.setUniformValue("uColor", r.color);
            glDrawArrays(GL_TRIANGLES, r.first, r.count);
        }
        m_meshBuffer.release();
    }

    m_program.disableAttributeArray(0);
    m_program.disableAttributeArray(1);
    m_program.release();
}

void ModelViewer::mousePressEvent(QMouseEvent *event)
{
    setFocus();
    m_autoFrame = false;
    m_lastMouse = event->position().toPoint();
    m_dragButton = event->button();
    setCursor(m_dragButton == Qt::LeftButton ? Qt::ClosedHandCursor : Qt::SizeAllCursor);
    event->accept();
}

void ModelViewer::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragButton == Qt::NoButton)
        return;
    const QPoint pos = event->position().toPoint();
    const QPoint delta = pos - m_lastMouse;
    m_lastMouse = pos;
    if (m_dragButton == Qt::LeftButton) {
        m_yaw -= float(delta.x()) * 0.4f;
        m_pitch = qBound(-89.0f, m_pitch + float(delta.y()) * 0.4f, 89.0f);
    } else {
        // Desplazar: un píxel equivale a lo que mide un píxel a la distancia del objetivo
        const QVector3D forward = (m_target - eyePosition()).normalized();
        const QVector3D right = QVector3D::crossProduct(forward, QVector3D(0, 1, 0)).normalized();
        const QVector3D up = QVector3D::crossProduct(right, forward).normalized();
        const float perPixel = 2.0f * m_distance * std::tan(kFov * 0.5f * kPi / 180.0f) / float(qMax(1, height()));
        m_target += (-right * float(delta.x()) + up * float(delta.y())) * perPixel;
    }
    update();
}

void ModelViewer::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == m_dragButton) {
        m_dragButton = Qt::NoButton;
        unsetCursor();
    }
}

void ModelViewer::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
        frameScene();
}

void ModelViewer::wheelEvent(QWheelEvent *event)
{
    const float steps = float(event->angleDelta().y()) / 120.0f;
    if (steps == 0.0f)
        return;
    m_autoFrame = false;
    m_distance = qBound(m_radius * 0.01f, m_distance * std::pow(0.88f, steps), m_radius * 200.0f);
    update();
    event->accept();
}

void ModelViewer::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_F && event->modifiers() == Qt::NoModifier) {
        frameScene();
        return;
    }
    QOpenGLWidget::keyPressEvent(event);
}

void ModelViewer::resizeEvent(QResizeEvent *event)
{
    QOpenGLWidget::resizeEvent(event);
    if (m_autoFrame)
        frameScene();   // hasta que el usuario mueva la cámara, el encuadre sigue al tamaño
    positionOverlay();
}

void ModelViewer::updateOverlay()
{
    if (!m_error.isEmpty()) {
        m_info->setText(tr("%1 — no se pudo mostrar: %2").arg(m_fileName, m_error));
    } else {
        const QLocale locale;
        QString text = QStringLiteral("%1 · %2 · %3")
                           .arg(m_fileName,
                                m_scene.meshes.size() == 1 ? tr("1 malla")
                                                           : tr("%1 mallas").arg(m_scene.meshes.size()),
                                tr("%1 triángulos").arg(locale.toString(qulonglong(m_scene.triangles))));
        if (m_scene.version > 0)
            text += QStringLiteral(" · FBX %1%2")
                        .arg(QString::number(m_scene.version / 1000.0, 'f', 1),
                             m_scene.binary ? tr(" binario") : QStringLiteral(" ASCII"));
        m_info->setText(text);
    }
    m_info->adjustSize();
    m_hint->adjustSize();
    m_frameButton->adjustSize();
    positionOverlay();
}

void ModelViewer::positionOverlay()
{
    const int margin = 10;
    m_info->move(margin, margin);
    m_hint->move(margin, height() - m_hint->height() - margin);
    m_frameButton->move(width() - m_frameButton->width() - margin, margin);
}
