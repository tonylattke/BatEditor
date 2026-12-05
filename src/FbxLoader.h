#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

// Lector mínimo de FBX (binario 7.x y ASCII 6.x/7.x) para el visor de modelos:
// extrae la geometría de las mallas con sus transformaciones, sin depender del SDK de Autodesk.
namespace Fbx {

// Descompresión zlib de los arrays binarios: (origen, tamaño, destino, tamaño esperado)
using Inflate = std::function<bool(const unsigned char *src, std::size_t srcLen,
                                   unsigned char *dst, std::size_t dstLen)>;

// Por cada esquina de triángulo: x y z, nx ny nz, u v (ya en coordenadas de la escena, Y hacia arriba)
constexpr int kFloatsPerVertex = 8;

struct Material {
    std::string name;
    float diffuse[3] = {0.8f, 0.8f, 0.8f};
    // Textura difusa: ruta tal como la guarda el FBX, ruta relativa y, si va incrustada, su contenido
    std::string textureFile;
    std::string textureRelative;
    std::vector<unsigned char> textureData;
    bool textureDataIsBase64 = false;   // FBX ASCII
};

struct Mesh {
    std::string name;
    int material = -1;   // índice en Scene::materials o -1
    std::vector<float> vertices;
};

struct Scene {
    std::vector<Mesh> meshes;
    std::vector<Material> materials;
    float min[3] = {0, 0, 0};
    float max[3] = {0, 0, 0};
    std::size_t triangles = 0;
    int version = 0;
    bool binary = false;
};

bool load(const std::vector<unsigned char> &bytes, const Inflate &inflate, Scene *scene, std::string *error);

} // namespace Fbx
