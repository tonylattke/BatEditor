#include "ModelViewer.h"

#include "Theme.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QMatrix4x4>
#include <QMouseEvent>
#include <QOpenGLTexture>
#include <QTimer>
#include <QToolButton>
#include <QVector2D>
#include <QWheelEvent>

#include <cmath>
#include <cstring>

namespace {

constexpr float kFov = 45.0f;   // grados, vertical
constexpr float kPi = 3.14159265358979f;
constexpr float kLookSpeed = 0.25f;   // grados por píxel
constexpr int kStride = Fbx::kFloatsPerVertex;

// Sin "#version": Qt adapta los calificadores de precisión a OpenGL de escritorio o ES
const char *kVertexShader = R"(
attribute highp vec3 aPos;
attribute highp vec3 aNormal;
attribute highp vec2 aUv;
uniform highp mat4 uMvp;
varying highp vec3 vNormal;
varying highp vec2 vUv;
void main()
{
    vNormal = aNormal;
    vUv = aUv;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char *kFragmentShader = R"(
varying highp vec3 vNormal;
varying highp vec2 vUv;
uniform highp vec3 uLightDir;
uniform highp vec3 uColor;
uniform highp float uLit;
uniform highp float uUseTexture;
uniform sampler2D uTexture;
void main()
{
    highp vec3 base = uColor;
    if (uUseTexture > 0.5)
        base = texture2D(uTexture, vUv).rgb;
    highp vec3 n = normalize(vNormal);
    highp float key = abs(dot(n, uLightDir));          // luz desde la cámara, por las dos caras
    highp float sky = 0.5 + 0.5 * n.y;                 // relleno suave desde arriba
    highp vec3 shaded = base * (0.16 + 0.66 * key + 0.22 * sky);
    gl_FragColor = vec4(mix(base, shaded, uLit), 1.0);
}
)";

QVector3D plainColor(int index)
{
    // Grises azulados con un ligero cambio de tono por malla, para distinguirlas
    static const QVector3D palette[] = {
        {0.74f, 0.77f, 0.82f}, {0.80f, 0.74f, 0.66f}, {0.68f, 0.79f, 0.72f},
        {0.78f, 0.70f, 0.78f}, {0.70f, 0.76f, 0.86f}, {0.82f, 0.80f, 0.68f},
    };
    return palette[index % int(sizeof(palette) / sizeof(palette[0]))];
}

QString rgba(const QColor &c, int alpha)
{
    return QStringLiteral("rgba(%1, %2, %3, %4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(alpha);
}

QString labelStyle(const QColor &text)
{
    const Theme::Colors &c = Theme::colors();
    return QStringLiteral("background: %1; color: %2; border: 1px solid %3; border-radius: 4px; padding: 4px 8px;")
        .arg(rgba(c.panel, 210), text.name(), c.border.name());
}

QString toolbarStyle()
{
    const Theme::Colors &c = Theme::colors();
    return QStringLiteral(
               "QToolButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px;"
               " padding: 3px 9px; }"
               "QToolButton:hover { border-color: %4; }"
               "QToolButton:checked { background: %4; color: %5; border-color: %4; }"
               "QToolButton:disabled { color: %6; }")
        .arg(rgba(c.panel, 220), c.foreground.name(), c.border.name(), c.accent.name(), c.background.name(),
             c.muted.name());
}

bool isFlyKey(int key)
{
    return key == Qt::Key_W || key == Qt::Key_A || key == Qt::Key_S || key == Qt::Key_D || key == Qt::Key_Q
        || key == Qt::Key_E;
}

bool isArrowKey(int key)
{
    return key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_Left || key == Qt::Key_Right;
}

} // namespace

ModelViewer::ModelViewer(QWidget *parent)
    : QOpenGLWidget(parent)
    , m_meshBuffer(QOpenGLBuffer::VertexBuffer)
    , m_wireBuffer(QOpenGLBuffer::VertexBuffer)
    , m_gridBuffer(QOpenGLBuffer::VertexBuffer)
{
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(120, 120);
    setContextMenuPolicy(Qt::NoContextMenu);   // el botón derecho es para la cámara

    m_info = new QLabel(this);
    m_info->setStyleSheet(labelStyle(Theme::colors().foreground));
    m_info->setAttribute(Qt::WA_TransparentForMouseEvents);

    m_hint = new QLabel(tr("Derecho + arrastrar: mirar · Derecho + WASD/QE: volar (rueda: velocidad) · "
                           "Izquierdo: avanzar/girar · Central: desplazar · Alt + izquierdo: orbitar · "
                           "F: encuadrar"),
                        this);
    m_hint->setStyleSheet(labelStyle(Theme::colors().muted));
    m_hint->setAttribute(Qt::WA_TransparentForMouseEvents);

    m_toolbar = new QWidget(this);
    m_toolbar->setStyleSheet(toolbarStyle());
    auto *bar = new QHBoxLayout(m_toolbar);
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(6);

    m_materialsButton = new QToolButton(m_toolbar);
    m_materialsButton->setText(tr("Materiales"));
    m_materialsButton->setCheckable(true);
    m_materialsButton->setChecked(m_showMaterials);
    m_materialsButton->setCursor(Qt::PointingHandCursor);
    connect(m_materialsButton, &QToolButton::toggled, this, [this](bool on) {
        m_showMaterials = on;
        update();
        setFocus();
    });

    m_wireButton = new QToolButton(m_toolbar);
    m_wireButton->setText(tr("Wireframe"));
    m_wireButton->setToolTip(tr("Ver solo las aristas de los triángulos"));
    m_wireButton->setCheckable(true);
    m_wireButton->setCursor(Qt::PointingHandCursor);
    connect(m_wireButton, &QToolButton::toggled, this, [this](bool on) {
        m_wireframe = on;
        if (on && !m_wireBuilt && m_glReady) {
            makeCurrent();
            buildWireframe();
            doneCurrent();
        }
        update();
        setFocus();
    });

    m_frameButton = new QToolButton(m_toolbar);
    m_frameButton->setText(tr("Encuadrar"));
    m_frameButton->setToolTip(tr("Centrar la cámara en el objeto (F)"));
    m_frameButton->setCursor(Qt::PointingHandCursor);
    connect(m_frameButton, &QToolButton::clicked, this, [this] {
        frameScene();
        setFocus();
    });

    bar->addWidget(m_materialsButton);
    bar->addWidget(m_wireButton);
    bar->addWidget(m_frameButton);

    m_flyTimer = new QTimer(this);
    m_flyTimer->setInterval(16);
    connect(m_flyTimer, &QTimer::timeout, this, &ModelViewer::flyStep);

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
    qDeleteAll(m_textures);
    m_textures.clear();
    m_meshBuffer.destroy();
    m_wireBuffer.destroy();
    m_gridBuffer.destroy();
    m_wireBuilt = false;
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
    m_path = QFileInfo(path).absoluteFilePath();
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
        buildGrid();
        doneCurrent();
    }
    updateOverlay();
    update();
    return ok;
}

QVector3D ModelViewer::sceneCenter() const
{
    return QVector3D(m_scene.min[0] + m_scene.max[0], m_scene.min[1] + m_scene.max[1],
                     m_scene.min[2] + m_scene.max[2])
        * 0.5f;
}

QVector3D ModelViewer::forward() const
{
    const float yaw = m_yaw * kPi / 180.0f;
    const float pitch = m_pitch * kPi / 180.0f;
    return QVector3D(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
}

QVector3D ModelViewer::right() const
{
    return QVector3D::crossProduct(forward(), QVector3D(0, 1, 0)).normalized();
}

float ModelViewer::pixelSize() const
{
    const float distance = qMax(m_orbitDistance, m_radius * 0.05f);
    return 2.0f * distance * std::tan(kFov * 0.5f * kPi / 180.0f) / float(qMax(1, height()));
}

void ModelViewer::frameScene()
{
    const QVector3D min(m_scene.min[0], m_scene.min[1], m_scene.min[2]);
    const QVector3D max(m_scene.max[0], m_scene.max[1], m_scene.max[2]);
    m_radius = qMax((max - min).length() * 0.5f, 1e-3f);
    // Distancia para que la esfera que envuelve el objeto quepa en el campo de visión
    const float aspect = height() > 0 ? float(width()) / float(height()) : 1.0f;
    const float halfV = kFov * 0.5f * kPi / 180.0f;
    const float halfH = std::atan(std::tan(halfV) * aspect);
    m_orbitDistance = m_radius / std::sin(qMin(halfV, halfH)) * 1.08f;
    // Vista en tres cuartos, algo por encima, mirando al centro
    m_yaw = 215.0f;
    m_pitch = -22.0f;
    m_camera = sceneCenter() - forward() * m_orbitDistance;
    m_speed = m_radius * 0.8f;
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
    m_program.bindAttributeLocation("aUv", 2);
    if (!m_program.link())
        m_error = tr("No se pudo preparar OpenGL: %1").arg(m_program.log());
    m_meshBuffer.create();
    m_wireBuffer.create();
    m_gridBuffer.create();
    m_glReady = true;
    uploadScene();
    buildGrid();
    updateOverlay();
}

void ModelViewer::uploadScene()
{
    m_ranges.clear();
    m_wireRanges.clear();
    m_wireBuilt = false;
    std::size_t total = 0;
    for (const Fbx::Mesh &mesh : m_scene.meshes)
        total += mesh.vertices.size();
    m_meshBuffer.bind();
    if (total == 0 || total * sizeof(float) > 0x7fffffffu) {
        m_meshBuffer.allocate(0);
        m_meshBuffer.release();
    } else {
        m_meshBuffer.allocate(int(total * sizeof(float)));
        int offset = 0;   // en floats
        for (int i = 0; i < int(m_scene.meshes.size()); ++i) {
            const Fbx::Mesh &mesh = m_scene.meshes[std::size_t(i)];
            m_meshBuffer.write(int(offset * sizeof(float)), mesh.vertices.data(),
                               int(mesh.vertices.size() * sizeof(float)));
            m_ranges.append({offset / kStride, int(mesh.vertices.size() / kStride), mesh.material, plainColor(i)});
            offset += int(mesh.vertices.size());
        }
        m_meshBuffer.release();
    }
    uploadTextures();
    if (m_wireframe)
        buildWireframe();
}

QImage ModelViewer::textureImage(const Fbx::Material &material) const
{
    if (!material.textureData.empty()) {
        QByteArray bytes(reinterpret_cast<const char *>(material.textureData.data()),
                         qsizetype(material.textureData.size()));
        if (material.textureDataIsBase64)
            bytes = QByteArray::fromBase64(bytes);
        const QImage image = QImage::fromData(bytes);
        if (!image.isNull())
            return image;
    }
    // Rutas del FBX: absoluta, relativa al .fbx o, si se movió, solo el nombre junto al .fbx
    const QDir dir = QFileInfo(m_path).dir();
    QStringList candidates;
    for (const std::string &raw : {material.textureFile, material.textureRelative}) {
        QString p = QString::fromStdString(raw).replace(QLatin1Char('\\'), QLatin1Char('/'));
        while (p.contains(QLatin1String("//")) && !p.startsWith(QLatin1String("//")))
            p.replace(QLatin1String("//"), QLatin1String("/"));
        if (p.isEmpty())
            continue;
        candidates << (QDir::isAbsolutePath(p) ? p : dir.filePath(p));
        const QString name = p.section(QLatin1Char('/'), -1);
        candidates << dir.filePath(name) << dir.filePath(QStringLiteral("textures/") + name)
                   << dir.filePath(QStringLiteral("Textures/") + name);
    }
    for (const QString &candidate : std::as_const(candidates)) {
        if (!QFileInfo::exists(candidate))
            continue;
        const QImage image(candidate);
        if (!image.isNull())
            return image;
    }
    return QImage();
}

void ModelViewer::uploadTextures()
{
    qDeleteAll(m_textures);
    m_textures.clear();
    m_texturesFound = 0;
    for (int i = 0; i < int(m_scene.materials.size()); ++i) {
        const Fbx::Material &material = m_scene.materials[std::size_t(i)];
        if (material.textureFile.empty() && material.textureRelative.empty() && material.textureData.empty())
            continue;
        const QImage image = textureImage(material);
        if (image.isNull())
            continue;
        auto *texture = new QOpenGLTexture(image.convertToFormat(QImage::Format_RGBA8888));
        texture->setMinificationFilter(QOpenGLTexture::LinearMipMapLinear);
        texture->setMagnificationFilter(QOpenGLTexture::Linear);
        texture->setWrapMode(QOpenGLTexture::Repeat);
        m_textures.insert(i, texture);
        ++m_texturesFound;
    }
}

void ModelViewer::buildWireframe()
{
    // Tres aristas por triángulo (solo posiciones); se construye la primera vez que se pide
    m_wireRanges.clear();
    std::size_t triangles = 0;
    for (const Fbx::Mesh &mesh : m_scene.meshes)
        triangles += mesh.vertices.size() / (kStride * 3);
    m_wireBuilt = true;
    m_wireBuffer.bind();
    const std::size_t bytes = triangles * 6 * 3 * sizeof(float);
    if (bytes == 0 || bytes > 0x7fffffffu) {
        m_wireBuffer.allocate(0);
        m_wireBuffer.release();
        return;
    }
    m_wireBuffer.allocate(int(bytes));
    int vertexOffset = 0;
    std::vector<float> lines;
    for (int i = 0; i < int(m_scene.meshes.size()); ++i) {
        const Fbx::Mesh &mesh = m_scene.meshes[std::size_t(i)];
        const std::size_t tris = mesh.vertices.size() / (kStride * 3);
        lines.clear();
        lines.reserve(tris * 18);
        for (std::size_t t = 0; t < tris; ++t) {
            const float *v = mesh.vertices.data() + t * kStride * 3;
            static const int edges[3][2] = {{0, 1}, {1, 2}, {2, 0}};
            for (const auto &e : edges)
                for (int k : e)
                    lines.insert(lines.end(), v + k * kStride, v + k * kStride + 3);
        }
        m_wireBuffer.write(int(vertexOffset * 3 * sizeof(float)), lines.data(), int(lines.size() * sizeof(float)));
        m_wireRanges.append({vertexOffset, int(lines.size() / 3), mesh.material, plainColor(i)});
        vertexOffset += int(lines.size() / 3);
    }
    m_wireBuffer.release();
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
    const QVector3D center = sceneCenter();
    const float y = m_scene.meshes.empty() ? 0.0f : m_scene.min[1];
    const float cx = std::round(center.x() / step) * step;
    const float cz = std::round(center.z() / step) * step;

    QList<float> data;
    data.reserve((2 * lines + 1) * 4 * kStride);
    auto vertex = [&data, y](float x, float z) {
        data << x << y << z << 0.0f << 1.0f << 0.0f << 0.0f << 0.0f;
    };
    for (int i = -lines; i <= lines; ++i) {
        const float o = float(i) * step;
        vertex(cx + o, cz - lines * step);
        vertex(cx + o, cz + lines * step);
        vertex(cx - lines * step, cz + o);
        vertex(cx + lines * step, cz + o);
    }
    m_gridVertices = int(data.size() / kStride);
    m_gridBuffer.bind();
    m_gridBuffer.allocate(data.constData(), int(data.size() * sizeof(float)));
    m_gridBuffer.release();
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

    const QVector3D fwd = forward();
    const float toCenter = (m_camera - sceneCenter()).length();
    const float farPlane = toCenter + m_radius * 4.0f;
    const float nearPlane = qMax(farPlane * 0.0002f, 1e-6f);
    QMatrix4x4 projection;
    const float aspect = height() > 0 ? float(width()) / float(height()) : 1.0f;
    projection.perspective(kFov, aspect, nearPlane, farPlane);
    QMatrix4x4 view;
    view.lookAt(m_camera, m_camera + fwd, QVector3D(0, 1, 0));

    const int stride = int(kStride * sizeof(float));
    auto bindVertexLayout = [this, stride]() {
        m_program.enableAttributeArray(0);
        m_program.enableAttributeArray(1);
        m_program.enableAttributeArray(2);
        m_program.setAttributeBuffer(0, GL_FLOAT, 0, 3, stride);
        m_program.setAttributeBuffer(1, GL_FLOAT, int(3 * sizeof(float)), 3, stride);
        m_program.setAttributeBuffer(2, GL_FLOAT, int(6 * sizeof(float)), 2, stride);
    };

    m_program.bind();
    m_program.setUniformValue("uMvp", projection * view);
    m_program.setUniformValue("uLightDir", (-fwd + QVector3D(0.0f, 0.35f, 0.0f)).normalized());
    m_program.setUniformValue("uTexture", 0);
    m_program.setUniformValue("uUseTexture", 0.0f);

    // Rejilla
    if (m_gridVertices > 0) {
        const QColor grid = Theme::colors().border;
        m_gridBuffer.bind();
        bindVertexLayout();
        m_program.setUniformValue("uLit", 0.0f);
        m_program.setUniformValue("uColor", QVector3D(float(grid.redF()), float(grid.greenF()), float(grid.blueF())));
        glDrawArrays(GL_LINES, 0, m_gridVertices);
        m_gridBuffer.release();
    }

    auto materialColor = [this](const DrawRange &r) {
        if (m_showMaterials && r.material >= 0 && r.material < int(m_scene.materials.size())) {
            const float *d = m_scene.materials[std::size_t(r.material)].diffuse;
            return QVector3D(d[0], d[1], d[2]);
        }
        return r.plainColor;
    };

    if (m_wireframe) {
        // Solo aristas: posiciones sueltas; normal y UV constantes
        m_wireBuffer.bind();
        m_program.enableAttributeArray(0);
        m_program.disableAttributeArray(1);
        m_program.disableAttributeArray(2);
        m_program.setAttributeBuffer(0, GL_FLOAT, 0, 3, int(3 * sizeof(float)));
        m_program.setAttributeValue(1, QVector3D(0, 1, 0));
        m_program.setAttributeValue(2, QVector2D(0, 0));
        m_program.setUniformValue("uLit", 0.0f);
        for (const DrawRange &r : std::as_const(m_wireRanges)) {
            QVector3D color = materialColor(r);
            // Las aristas oscuras no se verían sobre el fondo
            const float light = qMax(color.x(), qMax(color.y(), color.z()));
            if (light < 0.55f)
                color = color + QVector3D(1, 1, 1) * (0.55f - light);
            m_program.setUniformValue("uColor", color);
            glDrawArrays(GL_LINES, r.first, r.count);
        }
        m_wireBuffer.release();
    } else if (!m_ranges.isEmpty()) {
        m_meshBuffer.bind();
        bindVertexLayout();
        m_program.setUniformValue("uLit", 1.0f);
        glActiveTexture(GL_TEXTURE0);
        for (const DrawRange &r : std::as_const(m_ranges)) {
            QOpenGLTexture *texture = m_showMaterials ? m_textures.value(r.material, nullptr) : nullptr;
            if (texture)
                texture->bind(0);
            m_program.setUniformValue("uUseTexture", texture ? 1.0f : 0.0f);
            m_program.setUniformValue("uColor", materialColor(r));
            glDrawArrays(GL_TRIANGLES, r.first, r.count);
            if (texture)
                texture->release(0);
        }
        m_meshBuffer.release();
    }

    m_program.disableAttributeArray(0);
    m_program.disableAttributeArray(1);
    m_program.disableAttributeArray(2);
    m_program.release();
}

// --- Cámara (controles del viewport de Unreal) --------------------------------

void ModelViewer::mousePressEvent(QMouseEvent *event)
{
    setFocus();
    m_autoFrame = false;
    m_lastMouse = event->position().toPoint();
    m_buttons = event->buttons();
    m_altDrag = event->modifiers().testFlag(Qt::AltModifier);
    setCursor(m_buttons.testFlag(Qt::RightButton) && !m_altDrag ? Qt::CrossCursor : Qt::ClosedHandCursor);
    updateFlyTimer();
    event->accept();
}

void ModelViewer::mouseMoveEvent(QMouseEvent *event)
{
    if (!m_buttons)
        return;
    const QPoint pos = event->position().toPoint();
    const QPoint delta = pos - m_lastMouse;
    m_lastMouse = pos;
    const float dx = float(delta.x());
    const float dy = float(delta.y());
    const QVector3D worldUp(0, 1, 0);
    const bool left = m_buttons.testFlag(Qt::LeftButton);
    const bool rightButton = m_buttons.testFlag(Qt::RightButton);
    const bool middle = m_buttons.testFlag(Qt::MiddleButton);

    if (m_altDrag) {
        const QVector3D pivot = m_camera + forward() * m_orbitDistance;
        if (middle || (left && rightButton)) {
            const QVector3D up = QVector3D::crossProduct(right(), forward()).normalized();
            m_camera += (-right() * dx + up * dy) * pixelSize();
        } else if (left) {
            // Orbitar alrededor del punto que hay delante
            m_yaw -= dx * kLookSpeed;
            m_pitch = qBound(-89.0f, m_pitch - dy * kLookSpeed, 89.0f);
            m_camera = pivot - forward() * m_orbitDistance;
        } else if (rightButton) {
            // Acercar/alejar respecto a ese punto
            m_orbitDistance = qBound(m_radius * 0.01f, m_orbitDistance * (1.0f + (dx + dy) * 0.005f),
                                     m_radius * 500.0f);
            m_camera = pivot - forward() * m_orbitDistance;
        }
    } else if (middle || (left && rightButton)) {
        // Desplazar arriba/abajo/izquierda/derecha
        m_camera += (right() * dx - worldUp * dy) * pixelSize();
    } else if (rightButton) {
        // Mirar alrededor sin moverse
        m_yaw -= dx * kLookSpeed;
        m_pitch = qBound(-89.0f, m_pitch - dy * kLookSpeed, 89.0f);
    } else if (left) {
        // Izquierdo: arriba/abajo avanza o retrocede por el suelo, izquierda/derecha gira
        m_yaw -= dx * kLookSpeed;
        QVector3D ground = forward();
        ground.setY(0.0f);
        if (ground.lengthSquared() > 1e-8f)
            m_camera -= ground.normalized() * dy * pixelSize() * 2.0f;
    }
    update();
}

void ModelViewer::mouseReleaseEvent(QMouseEvent *event)
{
    m_buttons = event->buttons();
    if (!m_buttons) {
        m_altDrag = false;
        unsetCursor();
    }
    updateFlyTimer();
}

void ModelViewer::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && !event->modifiers())
        frameScene();
}

void ModelViewer::wheelEvent(QWheelEvent *event)
{
    const float steps = float(event->angleDelta().y()) / 120.0f;
    if (steps == 0.0f)
        return;
    m_autoFrame = false;
    if (event->buttons().testFlag(Qt::RightButton)) {
        // Con el botón derecho pulsado, la rueda cambia la velocidad de vuelo
        m_speed = qBound(m_radius * 0.01f, m_speed * std::pow(1.25f, steps), m_radius * 50.0f);
        updateOverlay();
    } else {
        const float step = qMax(m_orbitDistance * 0.12f, m_radius * 0.02f) * steps;
        m_camera += forward() * step;
        m_orbitDistance = qMax(m_orbitDistance - step, m_radius * 0.05f);
    }
    update();
    event->accept();
}

void ModelViewer::keyPressEvent(QKeyEvent *event)
{
    const int key = event->key();
    const Qt::KeyboardModifiers mods = event->modifiers();
    if (key == Qt::Key_F && !m_buttons.testFlag(Qt::RightButton)
        && (mods == Qt::NoModifier || mods == Qt::KeypadModifier)) {
        frameScene();
        return;
    }
    if (isFlyKey(key) || isArrowKey(key)) {
        if (!event->isAutoRepeat()) {
            m_keys.insert(key);
            updateFlyTimer();
        }
        event->accept();
        return;
    }
    QOpenGLWidget::keyPressEvent(event);
}

void ModelViewer::keyReleaseEvent(QKeyEvent *event)
{
    if (!event->isAutoRepeat() && (isFlyKey(event->key()) || isArrowKey(event->key()))) {
        m_keys.remove(event->key());
        updateFlyTimer();
        event->accept();
        return;
    }
    QOpenGLWidget::keyReleaseEvent(event);
}

void ModelViewer::focusOutEvent(QFocusEvent *event)
{
    m_keys.clear();
    m_buttons = Qt::NoButton;
    updateFlyTimer();
    QOpenGLWidget::focusOutEvent(event);
}

void ModelViewer::updateFlyTimer()
{
    bool moving = false;
    for (int key : std::as_const(m_keys))
        if (isArrowKey(key) || (isFlyKey(key) && m_buttons.testFlag(Qt::RightButton)))
            moving = true;
    if (moving && !m_flyTimer->isActive()) {
        m_autoFrame = false;
        m_flyClock.start();
        m_flyTimer->start();
    } else if (!moving) {
        m_flyTimer->stop();
    }
}

void ModelViewer::flyStep()
{
    const float dt = qMin(float(m_flyClock.restart()) / 1000.0f, 0.1f);
    const bool flying = m_buttons.testFlag(Qt::RightButton);
    QVector3D move;
    if (m_keys.contains(Qt::Key_Up) || (flying && m_keys.contains(Qt::Key_W)))
        move += forward();
    if (m_keys.contains(Qt::Key_Down) || (flying && m_keys.contains(Qt::Key_S)))
        move -= forward();
    if (m_keys.contains(Qt::Key_Right) || (flying && m_keys.contains(Qt::Key_D)))
        move += right();
    if (m_keys.contains(Qt::Key_Left) || (flying && m_keys.contains(Qt::Key_A)))
        move -= right();
    if (flying && m_keys.contains(Qt::Key_E))
        move += QVector3D(0, 1, 0);
    if (flying && m_keys.contains(Qt::Key_Q))
        move -= QVector3D(0, 1, 0);
    if (move.isNull())
        return;
    m_camera += move.normalized() * m_speed * dt;
    update();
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
        QStringList parts{m_fileName,
                          m_scene.meshes.size() == 1 ? tr("1 malla") : tr("%1 mallas").arg(m_scene.meshes.size()),
                          tr("%1 triángulos").arg(locale.toString(qulonglong(m_scene.triangles)))};
        if (!m_scene.materials.empty()) {
            parts << (m_scene.materials.size() == 1 ? tr("1 material")
                                                    : tr("%1 materiales").arg(m_scene.materials.size()));
            if (m_glReady)
                parts << tr("%1 texturas").arg(m_texturesFound);
        }
        if (m_scene.version > 0)
            parts << QStringLiteral("FBX %1%2")
                         .arg(QString::number(m_scene.version / 1000.0, 'f', 1),
                              m_scene.binary ? tr(" binario") : QStringLiteral(" ASCII"));
        m_info->setText(parts.join(QStringLiteral(" · ")));
    }
    const bool hasMaterials = !m_scene.materials.empty();
    m_materialsButton->setEnabled(hasMaterials);
    m_materialsButton->setToolTip(hasMaterials ? tr("Mostrar los colores y texturas de los materiales del modelo")
                                               : tr("El modelo no tiene materiales"));
    m_hint->setToolTip(tr("Velocidad de vuelo: %1 unidades/s").arg(QString::number(double(m_speed), 'g', 3)));
    m_info->adjustSize();
    m_hint->adjustSize();
    m_toolbar->adjustSize();
    positionOverlay();
}

void ModelViewer::positionOverlay()
{
    const int margin = 10;
    m_toolbar->move(width() - m_toolbar->width() - margin, margin);
    m_info->setMaximumWidth(qMax(80, width() - m_toolbar->width() - 3 * margin));
    m_info->adjustSize();
    m_info->move(margin, margin);
    m_hint->setMaximumWidth(qMax(80, width() - 2 * margin));
    m_hint->setWordWrap(true);
    m_hint->adjustSize();
    m_hint->move(margin, height() - m_hint->height() - margin);
}
