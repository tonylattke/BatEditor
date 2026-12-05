#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

// Lectores propios de formatos de imagen que Qt no abre (o abre a medias):
// DDS (BC1-BC5, BC7 y sin comprimir), TGA (también RLE y con paleta), Radiance HDR,
// OpenEXR (escaneo sin comprimir, RLE, ZIP y ZIPS) y PSD/PSB (imagen compuesta).
// Todo en C++ estándar; el resultado es RGBA de 8 bits, fila superior primero.
namespace ImageDecode {

// Descompresión zlib: (origen, tamaño, destino, tamaño esperado)
using Inflate = std::function<bool(const unsigned char *src, std::size_t srcLen,
                                   unsigned char *dst, std::size_t dstLen)>;

enum class Format { Unknown, Dds, Tga, Hdr, Exr, Psd };

struct Image {
    int width = 0;
    int height = 0;
    std::vector<unsigned char> rgba;
    std::string description;   // p. ej. "DDS BC7", "OpenEXR ZIP half"
    bool highDynamicRange = false;
};

// Por la extensión (en minúsculas, sin punto) o, si no se reconoce, por la firma del contenido
Format formatFor(const std::string &suffix, const unsigned char *data, std::size_t size);

bool decode(Format format, const std::vector<unsigned char> &bytes, const Inflate &inflate, Image *image,
            std::string *error);

} // namespace ImageDecode
