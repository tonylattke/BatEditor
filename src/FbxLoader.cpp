#include "FbxLoader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

namespace Fbx {
namespace {

// --- Árbol de nodos genérico -------------------------------------------------

struct Prop {
    char type = 0;            // código FBX: Y C I F D L S R f d l i b (en ASCII: L, D, S o un array)
    double num = 0;           // valores numéricos sueltos
    std::int64_t inum = 0;
    std::string str;
    bool isArray = false;
    std::vector<double> darr; // arrays (siempre como double; los enteros de FBX caben sin pérdida)

    bool isNumber() const
    {
        return !isArray && (type == 'Y' || type == 'C' || type == 'I' || type == 'F' || type == 'D' || type == 'L');
    }
};

struct Node {
    std::string name;
    std::vector<Prop> props;
    std::vector<Node> children;

    const Node *child(const char *n) const
    {
        for (const Node &c : children)
            if (c.name == n)
                return &c;
        return nullptr;
    }
    std::string text(std::size_t i) const { return i < props.size() ? props[i].str : std::string(); }
};

// Array de un nodo: el array binario/ASCII ("*N { a: ... }") o, en FBX 6, todos los números sueltos
std::vector<double> numbers(const Node *n)
{
    std::vector<double> out;
    if (!n)
        return out;
    for (const Prop &p : n->props) {
        if (p.isArray)
            out.insert(out.end(), p.darr.begin(), p.darr.end());
        else if (p.isNumber())
            out.push_back(p.num);
    }
    return out;
}

// --- Binario -------------------------------------------------------------------

class BinaryReader
{
public:
    BinaryReader(const std::vector<unsigned char> &b, const Inflate &inflate, int version)
        : m_b(b), m_inflate(inflate), m_wide(version >= 7500)
    {
    }

    bool readTop(std::vector<Node> *out, std::string *error)
    {
        m_pos = 27;
        while (m_pos < m_b.size()) {
            Node n;
            bool isNull = false;
            if (!readNode(&n, &isNull, 0)) {
                *error = m_error.empty() ? std::string("archivo FBX dañado") : m_error;
                return false;
            }
            if (isNull)
                break;
            out->push_back(std::move(n));
        }
        return true;
    }

private:
    template <typename T>
    bool rd(T *v)
    {
        if (m_pos + sizeof(T) > m_b.size())
            return false;
        std::memcpy(v, m_b.data() + m_pos, sizeof(T));
        m_pos += sizeof(T);
        return true;
    }

    bool readCount(std::uint64_t *v)
    {
        if (m_wide)
            return rd(v);
        std::uint32_t x = 0;
        if (!rd(&x))
            return false;
        *v = x;
        return true;
    }

    bool readNode(Node *n, bool *isNull, int depth)
    {
        if (depth > 64)
            return false;
        std::uint64_t end = 0, count = 0, listLen = 0;
        std::uint8_t nameLen = 0;
        if (!readCount(&end) || !readCount(&count) || !readCount(&listLen) || !rd(&nameLen))
            return false;
        if (end == 0 && count == 0 && listLen == 0 && nameLen == 0) {
            *isNull = true;
            return true;
        }
        if (end > m_b.size() || end < m_pos || m_pos + nameLen > m_b.size())
            return false;
        n->name.assign(reinterpret_cast<const char *>(m_b.data() + m_pos), nameLen);
        m_pos += nameLen;
        const std::size_t propsEnd = m_pos + listLen;
        if (propsEnd > end)
            return false;
        n->props.reserve(std::size_t(std::min<std::uint64_t>(count, 64)));
        for (std::uint64_t i = 0; i < count; ++i) {
            Prop p;
            if (!readProp(&p))
                return false;
            n->props.push_back(std::move(p));
        }
        m_pos = propsEnd;
        while (m_pos < end) {
            Node c;
            bool childNull = false;
            if (!readNode(&c, &childNull, depth + 1))
                return false;
            if (childNull)
                break;
            n->children.push_back(std::move(c));
        }
        m_pos = std::size_t(end);
        return true;
    }

    template <typename T>
    void convert(const unsigned char *data, std::size_t count, std::vector<double> *out)
    {
        out->resize(count);
        for (std::size_t i = 0; i < count; ++i) {
            T v;
            std::memcpy(&v, data + i * sizeof(T), sizeof(T));
            (*out)[i] = double(v);
        }
    }

    bool readProp(Prop *p)
    {
        char type = 0;
        if (!rd(&type))
            return false;
        p->type = type;
        switch (type) {
        case 'Y': { std::int16_t v; if (!rd(&v)) return false; p->inum = v; p->num = v; return true; }
        case 'C': { std::uint8_t v; if (!rd(&v)) return false; p->inum = v; p->num = v; return true; }
        case 'I': { std::int32_t v; if (!rd(&v)) return false; p->inum = v; p->num = v; return true; }
        case 'F': { float v; if (!rd(&v)) return false; p->num = v; p->inum = std::int64_t(v); return true; }
        case 'D': { double v; if (!rd(&v)) return false; p->num = v; p->inum = std::int64_t(v); return true; }
        case 'L': { std::int64_t v; if (!rd(&v)) return false; p->inum = v; p->num = double(v); return true; }
        case 'S':
        case 'R': {
            std::uint32_t len = 0;
            if (!rd(&len) || m_pos + len > m_b.size())
                return false;
            p->str.assign(reinterpret_cast<const char *>(m_b.data() + m_pos), len);
            m_pos += len;
            return true;
        }
        case 'f': case 'd': case 'l': case 'i': case 'b': {
            std::uint32_t count = 0, encoding = 0, compressed = 0;
            if (!rd(&count) || !rd(&encoding) || !rd(&compressed))
                return false;
            if (m_pos + compressed > m_b.size() || count > (1u << 29))
                return false;
            const std::size_t elem = (type == 'd' || type == 'l') ? 8 : (type == 'b' ? 1 : 4);
            const std::size_t raw = std::size_t(count) * elem;
            const unsigned char *data = m_b.data() + m_pos;
            std::vector<unsigned char> buffer;
            if (encoding == 1) {
                buffer.resize(raw);
                if (raw > 0 && (!m_inflate || !m_inflate(data, compressed, buffer.data(), raw))) {
                    m_error = "no se pudo descomprimir un array del FBX";
                    return false;
                }
                data = buffer.data();
            } else if (compressed < raw) {
                return false;
            }
            m_pos += compressed;
            p->isArray = true;
            switch (type) {
            case 'f': convert<float>(data, count, &p->darr); break;
            case 'd': convert<double>(data, count, &p->darr); break;
            case 'l': convert<std::int64_t>(data, count, &p->darr); break;
            case 'i': convert<std::int32_t>(data, count, &p->darr); break;
            default: convert<std::uint8_t>(data, count, &p->darr); break;
            }
            return true;
        }
        default:
            m_error = std::string("tipo de propiedad FBX desconocido: ") + type;
            return false;
        }
    }

    const std::vector<unsigned char> &m_b;
    const Inflate &m_inflate;
    bool m_wide;
    std::size_t m_pos = 0;
    std::string m_error;
};

// --- ASCII ---------------------------------------------------------------------

class AsciiReader
{
public:
    explicit AsciiReader(const std::string &text) : m_p(text.c_str()), m_e(text.c_str() + text.size()) {}

    void readTop(std::vector<Node> *out) { readList(out, false, 0); }

private:
    static bool isNameChar(char c)
    {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '|' || c == '-' || c == '.';
    }

    void skipSpace(bool newlines)
    {
        while (m_p < m_e) {
            const char c = *m_p;
            if (c == ';') {
                while (m_p < m_e && *m_p != '\n')
                    ++m_p;
            } else if (c == ' ' || c == '\t' || c == '\r' || (newlines && c == '\n')) {
                ++m_p;
            } else {
                break;
            }
        }
    }

    void readList(std::vector<Node> *out, bool untilBrace, int depth)
    {
        while (true) {
            skipSpace(true);
            if (m_p >= m_e)
                return;
            if (*m_p == '}') {
                ++m_p;
                if (untilBrace)
                    return;
                continue;
            }
            const char *start = m_p;
            while (m_p < m_e && isNameChar(*m_p))
                ++m_p;
            if (m_p == start || m_p >= m_e || *m_p != ':') {
                // Algo inesperado: se salta la línea
                while (m_p < m_e && *m_p != '\n')
                    ++m_p;
                continue;
            }
            Node n;
            n.name.assign(start, m_p);
            ++m_p;   // ':'
            readNodeBody(&n, depth);
            out->push_back(std::move(n));
        }
    }

    void readNodeBody(Node *n, int depth)
    {
        skipSpace(false);
        if (m_p < m_e && *m_p != '{' && *m_p != '\n' && *m_p != '}') {
            while (m_p < m_e) {
                Prop p;
                if (!readValue(&p, depth))
                    break;
                n->props.push_back(std::move(p));
                skipSpace(false);
                if (m_p < m_e && *m_p == ',') {
                    ++m_p;
                    skipSpace(true);
                    continue;
                }
                break;
            }
        }
        skipSpace(false);
        if (m_p < m_e && *m_p == '{' && depth < 64) {
            ++m_p;
            readList(&n->children, true, depth + 1);
        }
    }

    bool readValue(Prop *p, int depth)
    {
        if (m_p >= m_e)
            return false;
        const char c = *m_p;
        if (c == '"') {
            const char *start = ++m_p;
            while (m_p < m_e && *m_p != '"')
                ++m_p;
            p->type = 'S';
            p->str.assign(start, m_p);
            if (m_p < m_e)
                ++m_p;
            return true;
        }
        if (c == '*') {
            // Array: *N { a: v, v, ... }
            ++m_p;
            while (m_p < m_e && std::isdigit(static_cast<unsigned char>(*m_p)))
                ++m_p;
            skipSpace(true);
            p->isArray = true;
            p->type = 'd';
            if (m_p < m_e && *m_p == '{') {
                ++m_p;
                std::vector<Node> inner;
                readList(&inner, true, depth + 1);
                for (const Node &a : inner)
                    if (a.name == "a")
                        p->darr = numbers(&a);
            }
            return true;
        }
        if (c == '-' || c == '+' || c == '.' || std::isdigit(static_cast<unsigned char>(c))) {
            const char *start = m_p;
            bool integral = true;
            while (m_p < m_e && (std::isdigit(static_cast<unsigned char>(*m_p)) || *m_p == '-' || *m_p == '+'
                                 || *m_p == '.' || *m_p == 'e' || *m_p == 'E')) {
                if (*m_p == '.' || *m_p == 'e' || *m_p == 'E')
                    integral = false;
                ++m_p;
            }
            const std::string token(start, m_p);
            if (integral) {
                p->type = 'L';
                p->inum = std::strtoll(token.c_str(), nullptr, 10);
                p->num = double(p->inum);
            } else {
                p->type = 'D';
                p->num = std::strtod(token.c_str(), nullptr);
                p->inum = std::int64_t(p->num);
            }
            return true;
        }
        if (std::isalpha(static_cast<unsigned char>(c))) {
            // Palabras sueltas (Shading: Y, ...)
            const char *start = m_p;
            while (m_p < m_e && isNameChar(*m_p))
                ++m_p;
            p->type = 'S';
            p->str.assign(start, m_p);
            return true;
        }
        return false;
    }

    const char *m_p;
    const char *m_e;
};

// --- Matemáticas mínimas -------------------------------------------------------

struct Mat {
    double m[16];   // por columnas, como OpenGL
    Mat() { for (int i = 0; i < 16; ++i) m[i] = (i % 5 == 0) ? 1.0 : 0.0; }

    double &at(int row, int col) { return m[col * 4 + row]; }
    double at(int row, int col) const { return m[col * 4 + row]; }

    Mat operator*(const Mat &o) const
    {
        Mat r;
        for (int row = 0; row < 4; ++row)
            for (int col = 0; col < 4; ++col) {
                double s = 0;
                for (int k = 0; k < 4; ++k)
                    s += at(row, k) * o.at(k, col);
                r.at(row, col) = s;
            }
        return r;
    }

    static Mat translation(double x, double y, double z)
    {
        Mat r;
        r.at(0, 3) = x; r.at(1, 3) = y; r.at(2, 3) = z;
        return r;
    }
    static Mat scaling(double x, double y, double z)
    {
        Mat r;
        r.at(0, 0) = x; r.at(1, 1) = y; r.at(2, 2) = z;
        return r;
    }
    static Mat rotation(int axis, double degrees)
    {
        const double a = degrees * 3.14159265358979323846 / 180.0;
        const double c = std::cos(a), s = std::sin(a);
        Mat r;
        const int i = (axis + 1) % 3, j = (axis + 2) % 3;
        r.at(i, i) = c; r.at(i, j) = -s;
        r.at(j, i) = s; r.at(j, j) = c;
        return r;
    }
    // Euler XYZ de FBX: primero X, luego Y, luego Z
    static Mat euler(const double *deg)
    {
        return rotation(2, deg[2]) * rotation(1, deg[1]) * rotation(0, deg[0]);
    }

    void point(const double *in, double *out) const
    {
        for (int r = 0; r < 3; ++r)
            out[r] = at(r, 0) * in[0] + at(r, 1) * in[1] + at(r, 2) * in[2] + at(r, 3);
    }

    // Matriz de cofactores del bloque 3x3: transforma normales (inversa traspuesta, sin escala)
    void normalMatrix(double n[9]) const
    {
        const double a = at(0, 0), b = at(0, 1), c = at(0, 2);
        const double d = at(1, 0), e = at(1, 1), f = at(1, 2);
        const double g = at(2, 0), h = at(2, 1), i = at(2, 2);
        n[0] = e * i - f * h; n[1] = -(d * i - f * g); n[2] = d * h - e * g;
        n[3] = -(b * i - c * h); n[4] = a * i - c * g; n[5] = -(a * h - b * g);
        n[6] = b * f - c * e; n[7] = -(a * f - c * d); n[8] = a * e - b * d;
        // n[fila*3 + col] = cofactor(fila, col); la normal es cof * v
    }
};

void normalize(double *v)
{
    const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-20) {
        v[0] /= l; v[1] /= l; v[2] /= l;
    } else {
        v[0] = 0; v[1] = 1; v[2] = 0;
    }
}

// --- Escena --------------------------------------------------------------------

std::string objectId(const Prop &p)
{
    if (p.type == 'L' || p.type == 'I')
        return std::to_string(p.inum);
    return p.str;
}

std::string cleanName(const std::string &raw)
{
    const std::size_t sep = raw.find(std::string("\0\x01", 2));
    if (sep != std::string::npos)
        return raw.substr(0, sep);   // binario: "Nombre\0\1Clase"
    const std::size_t colons = raw.find("::");
    if (colons != std::string::npos)
        return raw.substr(colons + 2);   // ASCII: "Clase::Nombre"
    return raw;
}

// Propiedad de Properties70 (P) o Properties60 (Property): los últimos `count` números
bool property(const Node *object, const char *name, double *out, int count)
{
    if (!object)
        return false;
    const Node *props = object->child("Properties70");
    if (!props)
        props = object->child("Properties60");
    if (!props)
        return false;
    for (const Node &p : props->children) {
        if ((p.name != "P" && p.name != "Property") || p.text(0) != name)
            continue;
        std::vector<double> values;
        for (const Prop &v : p.props)
            if (v.isNumber())
                values.push_back(v.num);
        if (int(values.size()) < count)
            return false;
        for (int i = 0; i < count; ++i)
            out[i] = values[values.size() - std::size_t(count) + std::size_t(i)];
        return true;
    }
    return false;
}

Mat localTransform(const Node *model)
{
    double t[3] = {0, 0, 0}, r[3] = {0, 0, 0}, s[3] = {1, 1, 1}, pre[3] = {0, 0, 0};
    property(model, "Lcl Translation", t, 3);
    property(model, "Lcl Rotation", r, 3);
    property(model, "Lcl Scaling", s, 3);
    property(model, "PreRotation", pre, 3);
    return Mat::translation(t[0], t[1], t[2]) * Mat::euler(pre) * Mat::euler(r) * Mat::scaling(s[0], s[1], s[2]);
}

Mat geometricTransform(const Node *model)
{
    double t[3] = {0, 0, 0}, r[3] = {0, 0, 0}, s[3] = {1, 1, 1};
    property(model, "GeometricTranslation", t, 3);
    property(model, "GeometricRotation", r, 3);
    property(model, "GeometricScaling", s, 3);
    return Mat::translation(t[0], t[1], t[2]) * Mat::euler(r) * Mat::scaling(s[0], s[1], s[2]);
}

struct Builder {
    std::map<std::string, const Node *> models;
    std::map<std::string, const Node *> geometries;
    std::map<std::string, const Node *> materials;
    std::map<std::string, const Node *> textures;
    std::map<std::string, const Node *> videos;
    std::map<std::string, std::vector<std::string>> modelMaterials;   // en el orden de las conexiones
    std::map<std::string, std::string> materialTexture;               // material → textura difusa
    std::map<std::string, std::string> textureVideo;                  // textura → vídeo (imagen incrustada)
    std::map<std::string, int> materialIndex;                         // material → Scene::materials
    std::map<std::string, std::string> modelParent;                 // modelo → modelo padre
    std::map<std::string, std::vector<std::string>> geometryModels; // geometría → modelos que la usan
    std::map<std::string, Mat> globalCache;

    Mat global(const std::string &id, int depth = 0)
    {
        const auto cached = globalCache.find(id);
        if (cached != globalCache.end())
            return cached->second;
        const auto m = models.find(id);
        if (m == models.end() || depth > 256)
            return Mat();
        Mat g = localTransform(m->second);
        const auto parent = modelParent.find(id);
        if (parent != modelParent.end() && parent->second != id)
            g = global(parent->second, depth + 1) * g;
        globalCache[id] = g;
        return g;
    }
};

// Capa por esquina (normales, UV, materiales): datos, índices y forma de asignarlos
struct Layer {
    std::vector<double> data;
    std::vector<double> index;
    std::string mapping;
    bool indexed = false;

    void read(const Node *layer, const char *dataName, const char *indexName)
    {
        if (!layer)
            return;
        data = numbers(layer->child(dataName));
        if (indexName)
            index = numbers(layer->child(indexName));
        if (const Node *n = layer->child("MappingInformationType"))
            mapping = n->text(0);
        if (const Node *n = layer->child("ReferenceInformationType"))
            indexed = n->text(0) == "IndexToDirect" || n->text(0) == "Index";
    }

    // Elemento (de `width` valores) para una esquina; -1 si no hay o no se entiende
    std::int64_t element(std::size_t corner, std::int64_t vertex, std::size_t polygon, int width) const
    {
        if (data.empty())
            return -1;
        std::int64_t idx;
        if (mapping == "ByPolygonVertex")
            idx = std::int64_t(corner);
        else if (mapping == "ByVertice" || mapping == "ByVertex")
            idx = vertex;
        else if (mapping == "ByPolygon")
            idx = std::int64_t(polygon);
        else if (mapping == "AllSame")
            idx = 0;
        else
            return -1;
        if (indexed) {
            if (idx < 0 || std::size_t(idx) >= index.size())
                return -1;
            idx = std::int64_t(index[std::size_t(idx)]);
        }
        if (idx < 0 || (std::size_t(idx) + 1) * std::size_t(width) > data.size())
            return -1;
        return idx;
    }
};

void appendMesh(const Node *geometry, const Mat &world, const std::vector<int> &materials, Scene *scene,
                const std::string &name)
{
    const std::vector<double> positions = numbers(geometry->child("Vertices"));
    const std::vector<double> polygon = numbers(geometry->child("PolygonVertexIndex"));
    const std::size_t vertexCount = positions.size() / 3;
    if (vertexCount == 0 || polygon.empty())
        return;

    // Normales, UV y material por polígono, si el archivo los trae
    Layer normals, uvs, materialLayer;
    normals.read(geometry->child("LayerElementNormal"), "Normals", "NormalsIndex");
    uvs.read(geometry->child("LayerElementUV"), "UV", "UVIndex");
    if (const Node *layer = geometry->child("LayerElementMaterial")) {
        materialLayer.read(layer, "Materials", nullptr);
        materialLayer.indexed = false;   // los valores ya son índices de material
    }

    double nm[9];
    world.normalMatrix(nm);

    // Una malla por material usado (índice local del modelo → malla)
    std::map<int, Mesh> parts;

    struct Corner { std::int64_t vertex; std::size_t corner; };
    std::vector<Corner> poly;
    std::size_t polygonIndex = 0;

    auto fileNormal = [&](const Corner &c, double *out) -> bool {
        const std::int64_t idx = normals.element(c.corner, c.vertex, polygonIndex, 3);
        if (idx < 0)
            return false;
        const double *n = &normals.data[std::size_t(idx) * 3];
        out[0] = nm[0] * n[0] + nm[1] * n[1] + nm[2] * n[2];
        out[1] = nm[3] * n[0] + nm[4] * n[1] + nm[5] * n[2];
        out[2] = nm[6] * n[0] + nm[7] * n[1] + nm[8] * n[2];
        normalize(out);
        return true;
    };

    auto emitPolygon = [&]() {
        if (poly.size() >= 3) {
            int local = 0;
            if (!materialLayer.data.empty()) {
                const std::int64_t m = materialLayer.element(poly[0].corner, poly[0].vertex, polygonIndex, 1);
                if (m >= 0)
                    local = int(materialLayer.data[std::size_t(m)]);
            }
            Mesh &mesh = parts[local];
            for (std::size_t k = 1; k + 1 < poly.size(); ++k) {
                const Corner tri[3] = {poly[0], poly[k], poly[k + 1]};
                double p[3][3];
                for (int v = 0; v < 3; ++v)
                    world.point(&positions[std::size_t(tri[v].vertex) * 3], p[v]);
                const double e1[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]};
                const double e2[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
                double face[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                                  e1[0] * e2[1] - e1[1] * e2[0]};
                normalize(face);
                for (int v = 0; v < 3; ++v) {
                    double n[3];
                    if (!fileNormal(tri[v], n)) {
                        n[0] = face[0]; n[1] = face[1]; n[2] = face[2];
                    }
                    for (int a = 0; a < 3; ++a)
                        mesh.vertices.push_back(float(p[v][a]));
                    for (int a = 0; a < 3; ++a)
                        mesh.vertices.push_back(float(n[a]));
                    const std::int64_t uv = uvs.element(tri[v].corner, tri[v].vertex, polygonIndex, 2);
                    mesh.vertices.push_back(uv >= 0 ? float(uvs.data[std::size_t(uv) * 2]) : 0.0f);
                    mesh.vertices.push_back(uv >= 0 ? float(uvs.data[std::size_t(uv) * 2 + 1]) : 0.0f);
                    for (int a = 0; a < 3; ++a) {
                        scene->min[a] = std::min(scene->min[a], float(p[v][a]));
                        scene->max[a] = std::max(scene->max[a], float(p[v][a]));
                    }
                }
                ++scene->triangles;
            }
        }
        poly.clear();
        ++polygonIndex;
    };

    for (std::size_t corner = 0; corner < polygon.size(); ++corner) {
        std::int64_t idx = std::int64_t(polygon[corner]);
        const bool last = idx < 0;
        if (last)
            idx = -idx - 1;
        if (std::size_t(idx) < vertexCount)
            poly.push_back({idx, corner});
        if (last)
            emitPolygon();
    }
    if (!poly.empty())
        emitPolygon();

    for (auto &part : parts) {
        if (part.second.vertices.empty())
            continue;
        part.second.name = name;
        const int local = part.first;
        part.second.material = (local >= 0 && local < int(materials.size())) ? materials[std::size_t(local)] : -1;
        scene->meshes.push_back(std::move(part.second));
    }
}

// Material de la escena para un nodo Material del FBX (se crea la primera vez que se usa)
int sceneMaterial(Builder &b, const std::string &id, Scene *scene)
{
    const auto known = b.materialIndex.find(id);
    if (known != b.materialIndex.end())
        return known->second;
    const auto node = b.materials.find(id);
    if (node == b.materials.end())
        return -1;
    Material m;
    if (node->second->props.size() > 1)
        m.name = cleanName(node->second->text(1));
    double color[3];
    if (property(node->second, "DiffuseColor", color, 3) || property(node->second, "Diffuse", color, 3))
        for (int i = 0; i < 3; ++i)
            m.diffuse[i] = float(std::clamp(color[i], 0.0, 1.0));
    const auto tex = b.materialTexture.find(id);
    if (tex != b.materialTexture.end()) {
        if (const auto t = b.textures.find(tex->second); t != b.textures.end()) {
            const Node *texture = t->second;
            if (const Node *n = texture->child("FileName"))
                m.textureFile = n->text(0);
            else if (const Node *n2 = texture->child("Filename"))
                m.textureFile = n2->text(0);
            if (const Node *n = texture->child("RelativeFilename"))
                m.textureRelative = n->text(0);
            const auto video = b.textureVideo.find(tex->second);
            if (video != b.textureVideo.end()) {
                if (const auto v = b.videos.find(video->second); v != b.videos.end()) {
                    if (const Node *content = v->second->child("Content"); content && !content->props.empty()) {
                        const Prop &p = content->props[0];
                        if (!p.str.empty()) {
                            m.textureData.assign(p.str.begin(), p.str.end());
                            m.textureDataIsBase64 = p.type == 'S';
                        }
                    }
                    if (m.textureFile.empty())
                        if (const Node *n = v->second->child("Filename"))
                            m.textureFile = n->text(0);
                }
            }
        }
    }
    const int index = int(scene->materials.size());
    scene->materials.push_back(std::move(m));
    b.materialIndex[id] = index;
    return index;
}

bool buildScene(const std::vector<Node> &top, Scene *scene, std::string *error)
{
    const Node *objects = nullptr, *connections = nullptr, *settings = nullptr;
    for (const Node &n : top) {
        if (n.name == "Objects")
            objects = &n;
        else if (n.name == "Connections")
            connections = &n;
        else if (n.name == "GlobalSettings")
            settings = &n;
    }
    if (!objects) {
        *error = "el archivo no contiene objetos";
        return false;
    }

    Builder b;
    for (const Node &o : objects->children) {
        if (o.props.empty())
            continue;
        const std::string id = objectId(o.props[0]);
        if (o.name == "Model") {
            b.models[id] = &o;
            if (o.child("Vertices")) {   // FBX 6: la malla va dentro del modelo
                b.geometries[id] = &o;
                b.geometryModels[id].push_back(id);
            }
        } else if (o.name == "Geometry" && o.child("Vertices")) {
            b.geometries[id] = &o;
        } else if (o.name == "Material") {
            b.materials[id] = &o;
        } else if (o.name == "Texture") {
            b.textures[id] = &o;
        } else if (o.name == "Video") {
            b.videos[id] = &o;
        }
    }
    if (connections) {
        for (const Node &c : connections->children) {
            if ((c.name != "C" && c.name != "Connect") || c.props.size() < 3)
                continue;
            const std::string kind = c.text(0);
            const std::string child = objectId(c.props[1]);
            const std::string parent = objectId(c.props[2]);
            if (b.textures.count(child) && b.materials.count(parent)) {
                // Textura de un material: la difusa manda; si no hay nombre de canal, la primera
                const std::string channel = kind == "OP" ? c.text(3) : std::string();
                const bool diffuse = channel == "DiffuseColor" || channel == "Diffuse" || channel == "Maya|baseColor"
                    || channel == "base_color" || channel == "BaseColor";
                if (diffuse || !b.materialTexture.count(parent))
                    b.materialTexture[parent] = child;
                continue;
            }
            if (b.videos.count(child) && b.textures.count(parent)) {
                b.textureVideo[parent] = child;
                continue;
            }
            if (kind != "OO")
                continue;
            if (b.materials.count(child) && b.models.count(parent)) {
                b.modelMaterials[parent].push_back(child);
            } else if (b.geometries.count(child) && b.models.count(parent)) {
                auto &list = b.geometryModels[child];
                if (std::find(list.begin(), list.end(), parent) == list.end())
                    list.push_back(parent);
            } else if (b.models.count(child) && b.models.count(parent)) {
                b.modelParent[child] = parent;
            }
        }
    }

    // Ejes del archivo → Y hacia arriba
    double up = 1, upSign = 1;
    if (settings) {
        property(settings, "UpAxis", &up, 1);
        property(settings, "UpAxisSign", &upSign, 1);
    }
    Mat axis;
    if (int(up) == 2)
        axis = Mat::rotation(0, -90);
    else if (int(up) == 0)
        axis = Mat::rotation(2, 90);
    if (upSign < 0)
        axis = Mat::rotation(0, 180) * axis;

    for (int a = 0; a < 3; ++a) {
        scene->min[a] = 1e30f;
        scene->max[a] = -1e30f;
    }
    for (const auto &g : b.geometries) {
        const auto users = b.geometryModels.find(g.first);
        const std::string geoName = g.second->props.size() > 1 ? cleanName(g.second->text(1)) : std::string();
        if (users == b.geometryModels.end() || users->second.empty()) {
            appendMesh(g.second, axis, {}, scene, geoName);
            continue;
        }
        for (const std::string &modelId : users->second) {
            const Node *model = b.models[modelId];
            const std::string name = model->props.size() > 1 ? cleanName(model->text(1)) : geoName;
            std::vector<int> materials;
            for (const std::string &materialId : b.modelMaterials[modelId])
                materials.push_back(sceneMaterial(b, materialId, scene));
            appendMesh(g.second, axis * b.global(modelId) * geometricTransform(model), materials, scene, name);
        }
    }
    if (scene->meshes.empty()) {
        for (int a = 0; a < 3; ++a)
            scene->min[a] = scene->max[a] = 0;
        *error = "el archivo no contiene mallas";
        return false;
    }
    return true;
}

} // namespace

bool load(const std::vector<unsigned char> &bytes, const Inflate &inflate, Scene *scene, std::string *error)
{
    *scene = Scene();
    std::string err;
    std::vector<Node> top;
    static const char magic[] = "Kaydara FBX Binary  ";
    if (bytes.size() >= 27 && std::memcmp(bytes.data(), magic, sizeof(magic) - 1) == 0) {
        std::uint32_t version = 0;
        std::memcpy(&version, bytes.data() + 23, 4);
        scene->version = int(version);
        scene->binary = true;
        BinaryReader reader(bytes, inflate, scene->version);
        if (!reader.readTop(&top, &err)) {
            if (error)
                *error = err;
            return false;
        }
    } else {
        const std::string text(bytes.begin(), bytes.end());
        if (text.find("FBXHeaderExtension") == std::string::npos && text.find("Objects") == std::string::npos) {
            if (error)
                *error = "no es un archivo FBX";
            return false;
        }
        AsciiReader reader(text);
        reader.readTop(&top);
        for (const Node &n : top) {
            if (n.name != "FBXHeaderExtension")
                continue;
            if (const Node *v = n.child("FBXVersion"); v && !v->props.empty())
                scene->version = int(v->props[0].inum);
        }
    }
    if (!buildScene(top, scene, &err)) {
        if (error)
            *error = err;
        return false;
    }
    return true;
}

} // namespace Fbx
