#include "ImageDecoders.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace ImageDecode {
namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr std::size_t kMaxPixels = std::size_t(1) << 28;   // 268 Mpx: tope contra archivos dañados

bool fail(std::string *error, const char *message)
{
    if (error)
        *error = message;
    return false;
}

bool allocate(Image *image, int width, int height, std::string *error)
{
    if (width <= 0 || height <= 0 || std::size_t(width) * std::size_t(height) > kMaxPixels)
        return fail(error, "dimensiones de imagen no válidas");
    image->width = width;
    image->height = height;
    image->rgba.assign(std::size_t(width) * std::size_t(height) * 4, 0);
    return true;
}

u16 le16(const u8 *p) { return u16(p[0] | (p[1] << 8)); }
u32 le32(const u8 *p) { return u32(p[0]) | (u32(p[1]) << 8) | (u32(p[2]) << 16) | (u32(p[3]) << 24); }
u64 le64(const u8 *p) { return u64(le32(p)) | (u64(le32(p + 4)) << 32); }
u16 be16(const u8 *p) { return u16((p[0] << 8) | p[1]); }
u32 be32(const u8 *p) { return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | u32(p[3]); }
u64 be64(const u8 *p) { return (u64(be32(p)) << 32) | u64(be32(p + 4)); }

float halfToFloat(u16 h)
{
    const u32 sign = u32(h >> 15) << 31;
    int exponent = (h >> 10) & 0x1f;
    u32 mantissa = h & 0x3ff;
    u32 bits;
    if (exponent == 0) {
        if (mantissa == 0) {
            bits = sign;
        } else {   // subnormal
            exponent = 1;
            while (!(mantissa & 0x400)) {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x3ff;
            bits = sign | (u32(exponent + 127 - 15) << 23) | (mantissa << 13);
        }
    } else if (exponent == 31) {
        bits = sign | 0x7f800000u | (mantissa << 13);
    } else {
        bits = sign | (u32(exponent + 127 - 15) << 23) | (mantissa << 13);
    }
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

// Lineal → sRGB de 8 bits (los formatos HDR guardan luz lineal)
u8 linearToSrgb8(float v)
{
    if (!(v > 0.0f))
        return 0;
    if (v >= 1.0f)
        return 255;
    const float s = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    return u8(std::lround(s * 255.0f));
}

u8 unit8(float v)
{
    if (!(v > 0.0f))
        return 0;
    if (v >= 1.0f)
        return 255;
    return u8(std::lround(v * 255.0f));
}

void flipVertical(Image *image)
{
    const std::size_t row = std::size_t(image->width) * 4;
    std::vector<u8> tmp(row);
    for (int y = 0; y < image->height / 2; ++y) {
        u8 *a = image->rgba.data() + std::size_t(y) * row;
        u8 *b = image->rgba.data() + std::size_t(image->height - 1 - y) * row;
        std::memcpy(tmp.data(), a, row);
        std::memcpy(a, b, row);
        std::memcpy(b, tmp.data(), row);
    }
}

// ============================================================================
// TGA
// ============================================================================

bool decodeTga(const std::vector<u8> &b, Image *image, std::string *error)
{
    if (b.size() < 18)
        return fail(error, "archivo TGA demasiado corto");
    const u8 *h = b.data();
    const int idLength = h[0];
    const int colorMapType = h[1];
    const int type = h[2];
    const int mapFirst = le16(h + 3);
    const int mapLength = le16(h + 5);
    const int mapDepth = h[7];
    const int width = le16(h + 12);
    const int height = le16(h + 14);
    const int depth = h[16];
    const int descriptor = h[17];
    const int alphaBits = descriptor & 0x0f;
    const bool rle = type >= 9;
    const int base = rle ? type - 8 : type;
    if (base != 1 && base != 2 && base != 3)
        return fail(error, "tipo de TGA no soportado");
    if (base == 1 && colorMapType != 1)
        return fail(error, "TGA con paleta sin paleta");
    if (!allocate(image, width, height, error))
        return false;

    std::size_t pos = 18 + std::size_t(idLength);
    // Paleta
    std::vector<u8> palette;   // RGBA
    if (colorMapType == 1) {
        const int entryBytes = (mapDepth + 7) / 8;
        const std::size_t size = std::size_t(mapLength) * std::size_t(entryBytes);
        if (pos + size > b.size())
            return fail(error, "paleta TGA incompleta");
        palette.resize(std::size_t(mapLength) * 4);
        for (int i = 0; i < mapLength; ++i) {
            const u8 *e = b.data() + pos + std::size_t(i) * std::size_t(entryBytes);
            u8 *out = &palette[std::size_t(i) * 4];
            if (entryBytes == 2) {
                const u16 v = le16(e);
                out[0] = u8(((v >> 10) & 31) * 255 / 31);
                out[1] = u8(((v >> 5) & 31) * 255 / 31);
                out[2] = u8((v & 31) * 255 / 31);
                out[3] = 255;
            } else if (entryBytes >= 3) {
                out[0] = e[2];
                out[1] = e[1];
                out[2] = e[0];
                out[3] = entryBytes == 4 ? e[3] : 255;
            }
        }
        pos += size;
    }

    const int pixelBytes = (depth + 7) / 8;
    if (pixelBytes < 1 || pixelBytes > 4)
        return fail(error, "profundidad de TGA no soportada");

    auto decodePixel = [&](const u8 *p, u8 *out) {
        if (base == 1) {
            const int index = (pixelBytes == 2 ? le16(p) : p[0]) - mapFirst;
            if (index >= 0 && index < mapLength)
                std::memcpy(out, &palette[std::size_t(index) * 4], 4);
            else
                out[0] = out[1] = out[2] = 0, out[3] = 255;
        } else if (base == 3) {
            out[0] = out[1] = out[2] = p[0];
            out[3] = pixelBytes == 2 ? p[1] : 255;
        } else if (pixelBytes == 2) {
            const u16 v = le16(p);
            out[0] = u8(((v >> 10) & 31) * 255 / 31);
            out[1] = u8(((v >> 5) & 31) * 255 / 31);
            out[2] = u8((v & 31) * 255 / 31);
            out[3] = (alphaBits == 1 && !(v & 0x8000)) ? 0 : 255;
        } else {
            out[0] = p[2];
            out[1] = p[1];
            out[2] = p[0];
            out[3] = pixelBytes == 4 ? p[3] : 255;
        }
    };

    const std::size_t total = std::size_t(width) * std::size_t(height);
    u8 *dst = image->rgba.data();
    if (!rle) {
        if (pos + total * std::size_t(pixelBytes) > b.size())
            return fail(error, "datos TGA incompletos");
        for (std::size_t i = 0; i < total; ++i)
            decodePixel(b.data() + pos + i * std::size_t(pixelBytes), dst + i * 4);
    } else {
        std::size_t i = 0;
        while (i < total) {
            if (pos >= b.size())
                return fail(error, "datos TGA RLE incompletos");
            const u8 header = b[pos++];
            const std::size_t count = std::size_t(header & 0x7f) + 1;
            if (header & 0x80) {
                if (pos + std::size_t(pixelBytes) > b.size())
                    return fail(error, "datos TGA RLE incompletos");
                u8 px[4];
                decodePixel(b.data() + pos, px);
                pos += std::size_t(pixelBytes);
                for (std::size_t k = 0; k < count && i < total; ++k, ++i)
                    std::memcpy(dst + i * 4, px, 4);
            } else {
                if (pos + count * std::size_t(pixelBytes) > b.size())
                    return fail(error, "datos TGA RLE incompletos");
                for (std::size_t k = 0; k < count && i < total; ++k, ++i, pos += std::size_t(pixelBytes))
                    decodePixel(b.data() + pos, dst + i * 4);
            }
        }
    }

    // 32 bits con el canal alfa entero a 0: muchos programas no lo rellenan → opaco
    if (base == 2 && pixelBytes == 4) {
        bool anyAlpha = false;
        for (std::size_t i = 0; i < total && !anyAlpha; ++i)
            anyAlpha = dst[i * 4 + 3] != 0;
        if (!anyAlpha)
            for (std::size_t i = 0; i < total; ++i)
                dst[i * 4 + 3] = 255;
    }
    if (descriptor & 0x10) {   // de derecha a izquierda
        for (int y = 0; y < height; ++y) {
            u8 *row = dst + std::size_t(y) * std::size_t(width) * 4;
            for (int x = 0; x < width / 2; ++x)
                std::swap_ranges(row + x * 4, row + x * 4 + 4, row + (width - 1 - x) * 4);
        }
    }
    if (!(descriptor & 0x20))   // origen abajo (lo habitual)
        flipVertical(image);
    image->description = std::string("TGA") + (rle ? " RLE" : "") + (base == 1 ? " con paleta" : base == 3 ? " gris" : "");
    return true;
}

// ============================================================================
// Radiance HDR (RGBE)
// ============================================================================

bool decodeHdr(const std::vector<u8> &b, Image *image, std::string *error)
{
    std::size_t pos = 0;
    auto readLine = [&](std::string *line) {
        line->clear();
        while (pos < b.size() && b[pos] != '\n')
            line->push_back(char(b[pos++]));
        if (pos >= b.size())
            return false;
        ++pos;
        return true;
    };
    std::string line;
    if (!readLine(&line) || line.compare(0, 2, "#?") != 0)
        return fail(error, "no es un archivo Radiance HDR");
    while (true) {
        if (!readLine(&line))
            return fail(error, "cabecera HDR incompleta");
        if (line.empty() || line == "\r")
            break;
    }
    if (!readLine(&line))
        return fail(error, "falta la resolución del HDR");
    char yAxis[3] = {}, xAxis[3] = {};
    int height = 0, width = 0;
    if (std::sscanf(line.c_str(), "%2s %d %2s %d", yAxis, &height, xAxis, &width) != 4
        || (std::strcmp(yAxis, "-Y") != 0 && std::strcmp(yAxis, "+Y") != 0) || std::strcmp(xAxis, "+X") != 0)
        return fail(error, "orientación de HDR no soportada");
    if (!allocate(image, width, height, error))
        return false;

    std::vector<u8> scan(std::size_t(width) * 4);
    for (int y = 0; y < height; ++y) {
        const bool newRle = width >= 8 && width < 32768 && pos + 4 <= b.size() && b[pos] == 2 && b[pos + 1] == 2
            && !(b[pos + 2] & 0x80) && ((b[pos + 2] << 8) | b[pos + 3]) == width;
        if (newRle) {
            pos += 4;
            for (int c = 0; c < 4; ++c) {
                int x = 0;
                while (x < width) {
                    if (pos >= b.size())
                        return fail(error, "datos HDR incompletos");
                    int count = b[pos++];
                    if (count > 128) {
                        count -= 128;
                        if (pos >= b.size() || x + count > width)
                            return fail(error, "datos HDR dañados");
                        const u8 v = b[pos++];
                        for (int k = 0; k < count; ++k)
                            scan[std::size_t(x++) * 4 + std::size_t(c)] = v;
                    } else {
                        if (count == 0 || pos + std::size_t(count) > b.size() || x + count > width)
                            return fail(error, "datos HDR dañados");
                        for (int k = 0; k < count; ++k)
                            scan[std::size_t(x++) * 4 + std::size_t(c)] = b[pos++];
                    }
                }
            }
        } else {
            // Sin comprimir o con el RLE antiguo (píxel 1,1,1,n = repetir el anterior)
            int x = 0, shift = 0;
            while (x < width) {
                if (pos + 4 > b.size())
                    return fail(error, "datos HDR incompletos");
                const u8 *p = b.data() + pos;
                pos += 4;
                if (p[0] == 1 && p[1] == 1 && p[2] == 1 && x > 0) {
                    const int count = int(p[3]) << shift;
                    for (int k = 0; k < count && x < width; ++k, ++x)
                        std::memcpy(&scan[std::size_t(x) * 4], &scan[std::size_t(x - 1) * 4], 4);
                    shift += 8;
                } else {
                    std::memcpy(&scan[std::size_t(x++) * 4], p, 4);
                    shift = 0;
                }
            }
        }
        const int row = yAxis[0] == '-' ? y : height - 1 - y;
        u8 *out = image->rgba.data() + std::size_t(row) * std::size_t(width) * 4;
        for (int x = 0; x < width; ++x) {
            const u8 *p = &scan[std::size_t(x) * 4];
            const float f = p[3] ? std::ldexp(1.0f, int(p[3]) - 136) : 0.0f;
            out[x * 4 + 0] = linearToSrgb8(float(p[0]) * f);
            out[x * 4 + 1] = linearToSrgb8(float(p[1]) * f);
            out[x * 4 + 2] = linearToSrgb8(float(p[2]) * f);
            out[x * 4 + 3] = 255;
        }
    }
    image->description = "Radiance HDR";
    image->highDynamicRange = true;
    return true;
}

// ============================================================================
// OpenEXR
// ============================================================================

struct ExrChannel {
    std::string name;
    int type = 1;   // 0 UINT, 1 HALF, 2 FLOAT
    int xSampling = 1;
    int ySampling = 1;
    int size() const { return type == 1 ? 2 : 4; }
};

// Deshace el predictor y el entrelazado que aplican RLE, ZIP y ZIPS
void exrUnpredict(std::vector<u8> &data)
{
    for (std::size_t i = 1; i < data.size(); ++i)
        data[i] = u8(int(data[i - 1]) + int(data[i]) - 128);
    std::vector<u8> out(data.size());
    const std::size_t half = (data.size() + 1) / 2;
    for (std::size_t i = 0, k = 0; k < data.size(); ++i) {
        out[k++] = data[i];
        if (k < data.size())
            out[k++] = data[half + i];
    }
    data.swap(out);
}

bool decodeExr(const std::vector<u8> &b, const Inflate &inflate, Image *image, std::string *error)
{
    if (b.size() < 8 || le32(b.data()) != 20000630u)
        return fail(error, "no es un archivo OpenEXR");
    const u32 version = le32(b.data() + 4);
    if (version & 0x200)
        return fail(error, "OpenEXR por mosaicos (tiled) no soportado");
    if (version & 0x1800)
        return fail(error, "OpenEXR multiparte o profundo no soportado");

    std::size_t pos = 8;
    std::vector<ExrChannel> channels;
    int compression = 0;
    int xMin = 0, yMin = 0, xMax = -1, yMax = -1;
    bool haveWindow = false;
    auto readString = [&](std::string *s) {
        s->clear();
        while (pos < b.size() && b[pos] != 0)
            s->push_back(char(b[pos++]));
        if (pos >= b.size())
            return false;
        ++pos;
        return true;
    };
    while (true) {
        std::string name, type;
        if (!readString(&name))
            return fail(error, "cabecera EXR incompleta");
        if (name.empty())
            break;
        if (!readString(&type) || pos + 4 > b.size())
            return fail(error, "cabecera EXR incompleta");
        const u32 size = le32(b.data() + pos);
        pos += 4;
        if (pos + size > b.size())
            return fail(error, "cabecera EXR incompleta");
        const u8 *v = b.data() + pos;
        if (name == "channels" && type == "chlist") {
            std::size_t p = 0;
            while (p < size && v[p] != 0) {
                ExrChannel c;
                while (p < size && v[p] != 0)
                    c.name.push_back(char(v[p++]));
                ++p;
                if (p + 16 > size)
                    return fail(error, "lista de canales EXR dañada");
                c.type = int(le32(v + p));
                c.xSampling = int(le32(v + p + 8));
                c.ySampling = int(le32(v + p + 12));
                p += 16;
                channels.push_back(c);
            }
        } else if (name == "compression" && size >= 1) {
            compression = v[0];
        } else if (name == "dataWindow" && size >= 16) {
            xMin = int(le32(v));
            yMin = int(le32(v + 4));
            xMax = int(le32(v + 8));
            yMax = int(le32(v + 12));
            haveWindow = true;
        }
        pos += size;
    }
    if (!haveWindow || channels.empty())
        return fail(error, "cabecera EXR sin canales o sin ventana de datos");
    for (const ExrChannel &c : channels)
        if (c.xSampling != 1 || c.ySampling != 1 || c.type < 0 || c.type > 2)
            return fail(error, "canales EXR submuestreados no soportados");

    int linesPerBlock = 1;
    const char *compressionName = "sin comprimir";
    switch (compression) {
    case 0: break;
    case 1: compressionName = "RLE"; break;
    case 2: compressionName = "ZIPS"; break;
    case 3: compressionName = "ZIP"; linesPerBlock = 16; break;
    case 4: return fail(error, "compresión EXR PIZ no soportada (usa ZIP, ZIPS, RLE o ninguna)");
    case 5: return fail(error, "compresión EXR PXR24 no soportada");
    case 6: case 7: return fail(error, "compresión EXR B44 no soportada");
    default: return fail(error, "compresión EXR DWA no soportada");
    }

    const int width = xMax - xMin + 1;
    const int height = yMax - yMin + 1;
    if (!allocate(image, width, height, error))
        return false;

    // Canales a mostrar: R G B A (o con prefijo de capa "algo.R"); Y = luminancia
    auto findChannel = [&](const char *suffix) {
        for (std::size_t i = 0; i < channels.size(); ++i)
            if (channels[i].name == suffix)
                return int(i);
        const std::string dotted = std::string(".") + suffix;
        for (std::size_t i = 0; i < channels.size(); ++i) {
            const std::string &n = channels[i].name;
            if (n.size() > dotted.size() && n.compare(n.size() - dotted.size(), dotted.size(), dotted) == 0)
                return int(i);
        }
        return -1;
    };
    int rIndex = findChannel("R"), gIndex = findChannel("G"), bIndex = findChannel("B");
    const int aIndex = findChannel("A");
    if (rIndex < 0 && gIndex < 0 && bIndex < 0) {
        const int y = findChannel("Y");
        rIndex = gIndex = bIndex = y >= 0 ? y : 0;
    }

    std::size_t lineBytes = 0;
    std::vector<std::size_t> channelOffset;   // dentro de una línea
    for (const ExrChannel &c : channels) {
        channelOffset.push_back(lineBytes);
        lineBytes += std::size_t(c.size()) * std::size_t(width);
    }

    const int chunks = (height + linesPerBlock - 1) / linesPerBlock;
    if (pos + std::size_t(chunks) * 8 > b.size())
        return fail(error, "tabla de bloques EXR incompleta");
    std::vector<u8> block;
    auto value = [&](const u8 *line, int channel, int x) -> float {
        if (channel < 0)
            return 0.0f;
        const ExrChannel &c = channels[std::size_t(channel)];
        const u8 *p = line + channelOffset[std::size_t(channel)] + std::size_t(c.size()) * std::size_t(x);
        if (c.type == 1)
            return halfToFloat(le16(p));
        if (c.type == 2) {
            float f;
            const u32 bits = le32(p);
            std::memcpy(&f, &bits, 4);
            return f;
        }
        return float(le32(p)) / 4294967295.0f;
    };

    for (int chunk = 0; chunk < chunks; ++chunk) {
        const u64 offset = le64(b.data() + pos + std::size_t(chunk) * 8);
        if (offset + 8 > b.size())
            return fail(error, "bloque EXR fuera del archivo");
        const int y0 = int(le32(b.data() + offset));
        const u32 packed = le32(b.data() + offset + 4);
        if (offset + 8 + packed > b.size())
            return fail(error, "bloque EXR incompleto");
        const u8 *data = b.data() + offset + 8;
        const int first = y0 - yMin;
        const int lines = std::min(linesPerBlock, height - first);
        if (first < 0 || lines <= 0)
            continue;
        const std::size_t raw = lineBytes * std::size_t(lines);
        if (packed >= raw || compression == 0) {   // guardado sin comprimir
            if (packed < raw)
                return fail(error, "bloque EXR incompleto");
            block.assign(data, data + raw);
        } else if (compression == 1) {
            block.clear();
            block.reserve(raw);
            std::size_t p = 0;
            while (p < packed && block.size() < raw) {
                const int count = int(static_cast<signed char>(data[p++]));
                if (count < 0) {
                    const std::size_t n = std::size_t(-count);
                    if (p + n > packed)
                        return fail(error, "bloque EXR RLE dañado");
                    block.insert(block.end(), data + p, data + p + n);
                    p += n;
                } else {
                    if (p >= packed)
                        return fail(error, "bloque EXR RLE dañado");
                    block.insert(block.end(), std::size_t(count) + 1, data[p++]);
                }
            }
            if (block.size() != raw)
                return fail(error, "bloque EXR RLE dañado");
            exrUnpredict(block);
        } else {
            block.assign(raw, 0);
            if (!inflate || !inflate(data, packed, block.data(), raw))
                return fail(error, "no se pudo descomprimir un bloque EXR");
            exrUnpredict(block);
        }
        for (int l = 0; l < lines; ++l) {
            const u8 *line = block.data() + lineBytes * std::size_t(l);
            u8 *out = image->rgba.data() + std::size_t(first + l) * std::size_t(width) * 4;
            for (int x = 0; x < width; ++x) {
                out[x * 4 + 0] = linearToSrgb8(value(line, rIndex, x));
                out[x * 4 + 1] = linearToSrgb8(value(line, gIndex, x));
                out[x * 4 + 2] = linearToSrgb8(value(line, bIndex, x));
                out[x * 4 + 3] = aIndex >= 0 ? unit8(value(line, aIndex, x)) : 255;
            }
        }
    }
    const int pixelType = channels[std::size_t(std::max(rIndex, 0))].type;
    image->description = std::string("OpenEXR ") + compressionName
        + (pixelType == 1 ? " half" : pixelType == 2 ? " float" : " uint");
    image->highDynamicRange = true;
    return true;
}

// ============================================================================
// PSD / PSB (imagen compuesta guardada con "maximizar compatibilidad")
// ============================================================================

bool decodePsd(const std::vector<u8> &b, Image *image, std::string *error)
{
    if (b.size() < 26 || std::memcmp(b.data(), "8BPS", 4) != 0)
        return fail(error, "no es un archivo PSD");
    const int version = be16(b.data() + 4);
    if (version != 1 && version != 2)
        return fail(error, "versión de PSD no soportada");
    const bool psb = version == 2;
    const int channels = be16(b.data() + 12);
    const int height = int(be32(b.data() + 14));
    const int width = int(be32(b.data() + 18));
    const int depth = be16(b.data() + 22);
    const int mode = be16(b.data() + 24);
    if (depth != 8 && depth != 16 && depth != 32)
        return fail(error, "profundidad de PSD no soportada");
    if (mode != 1 && mode != 2 && mode != 3 && mode != 4 && mode != 8)
        return fail(error, "modo de color de PSD no soportado (solo RGB, gris, indexado y CMYK)");
    if (channels < 1 || channels > 56)
        return fail(error, "número de canales de PSD no válido");

    std::size_t pos = 26;
    auto skipSection = [&](bool wide) {
        if (pos + (wide ? 8 : 4) > b.size())
            return false;
        const u64 length = wide ? be64(b.data() + pos) : be32(b.data() + pos);
        pos += wide ? 8 : 4;
        if (pos + length > b.size())
            return false;
        pos += std::size_t(length);
        return true;
    };
    // Paleta (modo indexado)
    if (pos + 4 > b.size())
        return fail(error, "PSD incompleto");
    const u32 colorDataLength = be32(b.data() + pos);
    const u8 *palette = (mode == 2 && colorDataLength >= 768 && pos + 4 + 768 <= b.size()) ? b.data() + pos + 4 : nullptr;
    if (!skipSection(false) || !skipSection(false) || !skipSection(psb))
        return fail(error, "PSD incompleto");
    if (pos + 2 > b.size())
        return fail(error, "PSD sin imagen compuesta");
    const int compression = be16(b.data() + pos);
    pos += 2;
    if (!allocate(image, width, height, error))
        return false;

    const std::size_t bytesPerSample = std::size_t(depth / 8);
    const std::size_t rowBytes = std::size_t(width) * bytesPerSample;
    const int used = std::min(channels, mode == 4 ? 5 : (mode == 3 ? 4 : 2));
    std::vector<std::vector<u8>> planes(std::size_t(used), std::vector<u8>(rowBytes * std::size_t(height)));

    if (compression == 0) {
        for (int c = 0; c < used; ++c) {
            const std::size_t size = rowBytes * std::size_t(height);
            if (pos + size > b.size())
                return fail(error, "datos PSD incompletos");
            std::memcpy(planes[std::size_t(c)].data(), b.data() + pos, size);
            pos += size;
        }
    } else if (compression == 1) {
        const std::size_t countBytes = psb ? 4 : 2;
        const std::size_t rows = std::size_t(channels) * std::size_t(height);
        if (pos + rows * countBytes > b.size())
            return fail(error, "datos PSD incompletos");
        std::vector<u32> lengths(rows);
        for (std::size_t r = 0; r < rows; ++r)
            lengths[r] = psb ? be32(b.data() + pos + r * 4) : be16(b.data() + pos + r * 2);
        pos += rows * countBytes;
        for (int c = 0; c < used; ++c) {
            for (int y = 0; y < height; ++y) {
                const u32 length = lengths[std::size_t(c) * std::size_t(height) + std::size_t(y)];
                if (pos + length > b.size())
                    return fail(error, "datos PSD incompletos");
                const u8 *src = b.data() + pos;
                u8 *dst = planes[std::size_t(c)].data() + std::size_t(y) * rowBytes;
                std::size_t s = 0, d = 0;
                while (s < length && d < rowBytes) {   // PackBits
                    const int n = int(static_cast<signed char>(src[s++]));
                    if (n >= 0) {
                        const std::size_t count = std::min<std::size_t>(std::size_t(n) + 1, rowBytes - d);
                        if (s + count > length)
                            return fail(error, "datos PSD RLE dañados");
                        std::memcpy(dst + d, src + s, count);
                        s += std::size_t(n) + 1;
                        d += count;
                    } else if (n != -128) {
                        if (s >= length)
                            return fail(error, "datos PSD RLE dañados");
                        const std::size_t count = std::min<std::size_t>(std::size_t(1 - n), rowBytes - d);
                        std::memset(dst + d, src[s++], count);
                        d += count;
                    }
                }
                pos += length;
            }
        }
    } else {
        return fail(error, "compresión ZIP de PSD no soportada");
    }

    auto sample = [&](int c, std::size_t i) -> float {
        const u8 *p = planes[std::size_t(c)].data() + i * bytesPerSample;
        if (depth == 8)
            return float(p[0]) / 255.0f;
        if (depth == 16)
            return float(be16(p)) / 65535.0f;
        float f;
        const u32 bits = be32(p);
        std::memcpy(&f, &bits, 4);
        return f;
    };
    const std::size_t total = std::size_t(width) * std::size_t(height);
    u8 *out = image->rgba.data();
    for (std::size_t i = 0; i < total; ++i) {
        float r, g, bl, a = 1.0f;
        if (mode == 3) {
            r = sample(0, i);
            g = used > 1 ? sample(1, i) : r;
            bl = used > 2 ? sample(2, i) : r;
            if (used > 3)
                a = sample(3, i);
        } else if (mode == 4) {
            // CMYK de Photoshop: valores invertidos (1 = sin tinta)
            const float k = used > 3 ? sample(3, i) : 1.0f;
            r = sample(0, i) * k;
            g = (used > 1 ? sample(1, i) : 1.0f) * k;
            bl = (used > 2 ? sample(2, i) : 1.0f) * k;
            if (used > 4)
                a = sample(4, i);
        } else if (mode == 2 && palette && depth == 8) {
            const u8 index = planes[0][i];
            r = palette[index] / 255.0f;
            g = palette[256 + index] / 255.0f;
            bl = palette[512 + index] / 255.0f;
        } else {
            r = g = bl = sample(0, i);
            if (used > 1)
                a = sample(1, i);
        }
        if (depth == 32) {   // 32 bits = lineal
            out[i * 4 + 0] = linearToSrgb8(r);
            out[i * 4 + 1] = linearToSrgb8(g);
            out[i * 4 + 2] = linearToSrgb8(bl);
        } else {
            out[i * 4 + 0] = unit8(r);
            out[i * 4 + 1] = unit8(g);
            out[i * 4 + 2] = unit8(bl);
        }
        out[i * 4 + 3] = unit8(a);
    }
    image->description = std::string(psb ? "PSB" : "PSD") + " " + std::to_string(depth) + " bits"
        + (mode == 4 ? " CMYK" : mode == 1 || mode == 8 ? " gris" : mode == 2 ? " indexado" : "");
    image->highDynamicRange = depth == 32;
    return true;
}

// ============================================================================
// DDS
// ============================================================================

void rgb565(u16 v, u8 *out)
{
    const int r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
    out[0] = u8((r << 3) | (r >> 2));
    out[1] = u8((g << 2) | (g >> 4));
    out[2] = u8((b << 3) | (b >> 2));
    out[3] = 255;
}

// Bloque de color BC1 → 16 píxeles RGBA
void decodeBc1Color(const u8 *block, u8 out[16][4], bool allowAlpha)
{
    const u16 c0 = le16(block), c1 = le16(block + 2);
    u8 palette[4][4];
    rgb565(c0, palette[0]);
    rgb565(c1, palette[1]);
    if (c0 > c1 || !allowAlpha) {
        for (int i = 0; i < 3; ++i) {
            palette[2][i] = u8((2 * palette[0][i] + palette[1][i] + 1) / 3);
            palette[3][i] = u8((palette[0][i] + 2 * palette[1][i] + 1) / 3);
        }
        palette[2][3] = palette[3][3] = 255;
    } else {
        for (int i = 0; i < 3; ++i)
            palette[2][i] = u8((palette[0][i] + palette[1][i]) / 2);
        palette[2][3] = 255;
        palette[3][0] = palette[3][1] = palette[3][2] = palette[3][3] = 0;
    }
    const u32 indices = le32(block + 4);
    for (int i = 0; i < 16; ++i)
        std::memcpy(out[i], palette[(indices >> (2 * i)) & 3], 4);
}

// Bloque de un canal BC4 (también el alfa de BC3) → 16 valores
void decodeBc4(const u8 *block, u8 out[16], bool isSigned)
{
    int e0 = block[0], e1 = block[1];
    if (isSigned) {
        e0 = std::max(-127, int(static_cast<signed char>(block[0])));
        e1 = std::max(-127, int(static_cast<signed char>(block[1])));
    }
    int values[8];
    values[0] = e0;
    values[1] = e1;
    const int lo = isSigned ? -127 : 0, hi = isSigned ? 127 : 255;
    if (e0 > e1) {
        for (int i = 1; i < 7; ++i)
            values[i + 1] = ((7 - i) * e0 + i * e1) / 7;
    } else {
        for (int i = 1; i < 5; ++i)
            values[i + 1] = ((5 - i) * e0 + i * e1) / 5;
        values[6] = lo;
        values[7] = hi;
    }
    u64 bits = 0;
    for (int i = 0; i < 6; ++i)
        bits |= u64(block[2 + i]) << (8 * i);
    for (int i = 0; i < 16; ++i) {
        const int v = values[(bits >> (3 * i)) & 7];
        out[i] = isSigned ? u8((v + 127) * 255 / 254) : u8(v);
    }
}

// --- BC7 ----------------------------------------------------------------------

const u8 kBc7Partition2[64][16] = {
    {0,0,1,1,0,0,1,1,0,0,1,1,0,0,1,1}, {0,0,0,1,0,0,0,1,0,0,0,1,0,0,0,1}, {0,1,1,1,0,1,1,1,0,1,1,1,0,1,1,1},
    {0,0,0,1,0,0,1,1,0,0,1,1,0,1,1,1}, {0,0,0,0,0,0,0,1,0,0,0,1,0,0,1,1}, {0,0,1,1,0,1,1,1,0,1,1,1,1,1,1,1},
    {0,0,0,1,0,0,1,1,0,1,1,1,1,1,1,1}, {0,0,0,0,0,0,0,1,0,0,1,1,0,1,1,1}, {0,0,0,0,0,0,0,0,0,0,0,1,0,0,1,1},
    {0,0,1,1,0,1,1,1,1,1,1,1,1,1,1,1}, {0,0,0,0,0,0,0,1,0,1,1,1,1,1,1,1}, {0,0,0,0,0,0,0,0,0,0,0,1,0,1,1,1},
    {0,0,0,1,0,1,1,1,1,1,1,1,1,1,1,1}, {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1}, {0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1},
    {0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1}, {0,0,0,0,1,0,0,0,1,1,1,0,1,1,1,1}, {0,1,1,1,0,0,0,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,0,0,0,1,1,1,0}, {0,1,1,1,0,0,1,1,0,0,0,1,0,0,0,0}, {0,0,1,1,0,0,0,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,1,0,0,0,1,1,0,0,1,1,1,0}, {0,0,0,0,0,0,0,0,1,0,0,0,1,1,0,0}, {0,1,1,1,0,0,1,1,0,0,1,1,0,0,0,1},
    {0,0,1,1,0,0,0,1,0,0,0,1,0,0,0,0}, {0,0,0,0,1,0,0,0,1,0,0,0,1,1,0,0}, {0,1,1,0,0,1,1,0,0,1,1,0,0,1,1,0},
    {0,0,1,1,0,1,1,0,0,1,1,0,1,1,0,0}, {0,0,0,1,0,1,1,1,1,1,1,0,1,0,0,0}, {0,0,0,0,1,1,1,1,1,1,1,1,0,0,0,0},
    {0,1,1,1,0,0,0,1,1,0,0,0,1,1,1,0}, {0,0,1,1,1,0,0,1,1,0,0,1,1,1,0,0}, {0,1,0,1,0,1,0,1,0,1,0,1,0,1,0,1},
    {0,0,0,0,1,1,1,1,0,0,0,0,1,1,1,1}, {0,1,0,1,1,0,1,0,0,1,0,1,1,0,1,0}, {0,0,1,1,0,0,1,1,1,1,0,0,1,1,0,0},
    {0,0,1,1,1,1,0,0,0,0,1,1,1,1,0,0}, {0,1,0,1,0,1,0,1,1,0,1,0,1,0,1,0}, {0,1,1,0,1,0,0,1,0,1,1,0,1,0,0,1},
    {0,1,0,1,1,0,1,0,1,0,1,0,0,1,0,1}, {0,1,1,1,0,0,1,1,1,1,0,0,1,1,1,0}, {0,0,0,1,0,0,1,1,1,1,0,0,1,0,0,0},
    {0,0,1,1,0,0,1,0,0,1,0,0,1,1,0,0}, {0,0,1,1,1,0,1,1,1,1,0,1,1,1,0,0}, {0,1,1,0,1,0,0,1,1,0,0,1,0,1,1,0},
    {0,0,1,1,1,1,0,0,1,1,0,0,0,0,1,1}, {0,1,1,0,0,1,1,0,1,0,0,1,1,0,0,1}, {0,0,0,0,0,1,1,0,0,1,1,0,0,0,0,0},
    {0,1,0,0,1,1,1,0,0,1,0,0,0,0,0,0}, {0,0,1,0,0,1,1,1,0,0,1,0,0,0,0,0}, {0,0,0,0,0,0,1,0,0,1,1,1,0,0,1,0},
    {0,0,0,0,0,1,0,0,1,1,1,0,0,1,0,0}, {0,1,1,0,1,1,0,0,1,0,0,1,0,0,1,1}, {0,0,1,1,0,1,1,0,1,1,0,0,1,0,0,1},
    {0,1,1,0,0,0,1,1,1,0,0,1,1,1,0,0}, {0,0,1,1,1,0,0,1,1,1,0,0,0,1,1,0}, {0,1,1,0,1,1,0,0,1,1,0,0,1,0,0,1},
    {0,1,1,0,0,0,1,1,0,0,1,1,1,0,0,1}, {0,1,1,1,1,1,1,0,1,0,0,0,0,0,0,1}, {0,0,0,1,1,0,0,0,1,1,1,0,0,1,1,1},
    {0,0,0,0,1,1,1,1,0,0,1,1,0,0,1,1}, {0,0,1,1,0,0,1,1,1,1,1,1,0,0,0,0}, {0,0,1,0,0,0,1,0,1,1,1,0,1,1,1,0},
    {0,1,0,0,0,1,0,0,0,1,1,1,0,1,1,1},
};

const u8 kBc7Partition3[64][16] = {
    {0,0,1,1,0,0,1,1,0,2,2,1,2,2,2,2}, {0,0,0,1,0,0,1,1,2,2,1,1,2,2,2,1}, {0,0,0,0,2,0,0,1,2,2,1,1,2,2,1,1},
    {0,2,2,2,0,0,2,2,0,0,1,1,0,1,1,1}, {0,0,0,0,0,0,0,0,1,1,2,2,1,1,2,2}, {0,0,1,1,0,0,1,1,0,0,2,2,0,0,2,2},
    {0,0,2,2,0,0,2,2,1,1,1,1,1,1,1,1}, {0,0,1,1,0,0,1,1,2,2,1,1,2,2,1,1}, {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2},
    {0,0,0,0,1,1,1,1,1,1,1,1,2,2,2,2}, {0,0,0,0,1,1,1,1,2,2,2,2,2,2,2,2}, {0,0,1,2,0,0,1,2,0,0,1,2,0,0,1,2},
    {0,1,1,2,0,1,1,2,0,1,1,2,0,1,1,2}, {0,1,2,2,0,1,2,2,0,1,2,2,0,1,2,2}, {0,0,1,1,0,1,1,2,1,1,2,2,1,2,2,2},
    {0,0,1,1,2,0,0,1,2,2,0,0,2,2,2,0}, {0,0,0,1,0,0,1,1,0,1,1,2,1,1,2,2}, {0,1,1,1,0,0,1,1,2,0,0,1,2,2,0,0},
    {0,0,0,0,1,1,2,2,1,1,2,2,1,1,2,2}, {0,0,2,2,0,0,2,2,0,0,2,2,1,1,1,1}, {0,1,1,1,0,1,1,1,0,2,2,2,0,2,2,2},
    {0,0,0,1,0,0,0,1,2,2,2,1,2,2,2,1}, {0,0,0,0,0,0,1,1,0,1,2,2,0,1,2,2}, {0,0,0,0,1,1,0,0,2,2,1,0,2,2,1,0},
    {0,1,2,2,0,1,2,2,0,0,1,1,0,0,0,0}, {0,0,1,2,0,0,1,2,1,1,2,2,2,2,2,2}, {0,1,1,0,1,2,2,1,1,2,2,1,0,1,1,0},
    {0,0,0,0,0,1,1,0,1,2,2,1,1,2,2,1}, {0,0,2,2,1,1,0,2,1,1,0,2,0,0,2,2}, {0,1,1,0,0,1,1,0,2,0,0,2,2,2,2,2},
    {0,0,1,1,0,1,2,2,0,1,2,2,0,0,1,1}, {0,0,0,0,2,0,0,0,2,2,1,1,2,2,2,1}, {0,0,0,0,0,0,0,2,1,1,2,2,1,2,2,2},
    {0,2,2,2,0,0,2,2,0,0,1,2,0,0,1,1}, {0,0,1,1,0,0,1,2,0,0,2,2,0,2,2,2}, {0,1,2,0,0,1,2,0,0,1,2,0,0,1,2,0},
    {0,0,0,0,1,1,1,1,2,2,2,2,0,0,0,0}, {0,1,2,0,1,2,0,1,2,0,1,2,0,1,2,0}, {0,1,2,0,2,0,1,2,1,2,0,1,0,1,2,0},
    {0,0,1,1,2,2,0,0,1,1,2,2,0,0,1,1}, {0,0,1,1,1,1,2,2,2,2,0,0,0,0,1,1}, {0,1,0,1,0,1,0,1,2,2,2,2,2,2,2,2},
    {0,0,0,0,0,0,0,0,2,1,2,1,2,1,2,1}, {0,0,2,2,1,1,2,2,0,0,2,2,1,1,2,2}, {0,0,2,2,0,0,1,1,0,0,2,2,0,0,1,1},
    {0,2,2,0,1,2,2,1,0,2,2,0,1,2,2,1}, {0,1,0,1,2,2,2,2,2,2,2,2,0,1,0,1}, {0,0,0,0,2,1,2,1,2,1,2,1,2,1,2,1},
    {0,1,0,1,0,1,0,1,0,1,0,1,2,2,2,2}, {0,2,2,2,0,1,1,1,0,2,2,2,0,1,1,1}, {0,0,0,2,1,1,1,2,0,0,0,2,1,1,1,2},
    {0,0,0,0,2,1,1,2,2,1,1,2,2,1,1,2}, {0,2,2,2,0,1,1,1,0,1,1,1,0,2,2,2}, {0,0,0,2,1,1,1,2,1,1,1,2,0,0,0,2},
    {0,1,1,0,0,1,1,0,0,1,1,0,2,2,2,2}, {0,0,0,0,0,0,0,0,2,1,1,2,2,1,1,2}, {0,1,1,0,0,1,1,0,2,2,2,2,2,2,2,2},
    {0,0,2,2,0,0,1,1,0,0,1,1,0,0,2,2}, {0,0,2,2,1,1,2,2,1,1,2,2,0,0,2,2}, {0,0,0,0,0,0,0,0,0,0,0,0,2,1,1,2},
    {0,0,0,2,0,0,0,1,0,0,0,2,0,0,0,1}, {0,2,2,2,1,2,2,2,0,2,2,2,1,2,2,2}, {0,1,0,1,2,2,2,2,2,2,2,2,2,2,2,2},
    {0,1,1,1,2,0,1,1,2,2,0,1,2,2,2,0},
};

const u8 kBc7Anchor2[64] = {
    15,15,15,15,15,15,15,15, 15,15,15,15,15,15,15,15, 15, 2, 8, 2, 2, 8, 8,15, 2, 8, 2, 2, 8, 8, 2, 2,
    15,15, 6, 8, 2, 8,15,15, 2, 8, 2, 2, 2,15,15, 6, 6, 2, 6, 8,15,15, 2, 2, 15,15,15,15,15, 2, 2,15,
};
const u8 kBc7Anchor3a[64] = {
    3, 3,15,15, 8, 3,15,15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8,15, 3, 3, 6,10, 5, 8, 8, 6, 8, 5,15,15,
    8,15, 3, 5, 6,10, 8,15, 15, 3,15, 5,15,15,15,15, 3,15, 5, 5, 5, 8, 5,10, 5,10, 8,13,15,12, 3, 3,
};
const u8 kBc7Anchor3b[64] = {
    15, 8, 8, 3,15,15, 3, 8, 15,15,15,15,15,15,15, 8, 15, 8,15, 3,15, 8,15, 8, 3,15, 6,10,15,15,10, 8,
    15, 3,15,10,10, 8, 9,10, 6,15, 8,15, 3, 6, 6, 8, 15, 3,15,15,15,15,15,15, 15,15,15,15, 3,15,15, 8,
};

const u8 kBc7Weights2[4] = {0, 21, 43, 64};
const u8 kBc7Weights3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
const u8 kBc7Weights4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

struct BitReader {
    const u8 *data;
    int pos = 0;
    u32 read(int count)
    {
        u32 v = 0;
        for (int i = 0; i < count; ++i, ++pos)
            v |= u32((data[pos >> 3] >> (pos & 7)) & 1) << i;
        return v;
    }
};

int bc7Interpolate(int e0, int e1, int index, int bits)
{
    const u8 *weights = bits == 2 ? kBc7Weights2 : bits == 3 ? kBc7Weights3 : kBc7Weights4;
    const int w = weights[index];
    return ((64 - w) * e0 + w * e1 + 32) >> 6;
}

void decodeBc7(const u8 *block, u8 out[16][4])
{
    struct ModeInfo { int subsets, partitionBits, rotationBits, indexSelectionBits, colorBits, alphaBits,
                      endpointPBits, sharedPBits, indexBits, indexBits2; };
    static const ModeInfo modes[8] = {
        {3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},
        {2, 6, 0, 0, 7, 0, 1, 0, 2, 0}, {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
        {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, {2, 6, 0, 0, 5, 5, 1, 0, 2, 0},
    };
    int mode = 0;
    while (mode < 8 && !((block[0] >> mode) & 1))
        ++mode;
    if (mode == 8) {   // bloque reservado: negro transparente
        std::memset(out, 0, 16 * 4);
        return;
    }
    const ModeInfo &m = modes[mode];
    BitReader bits{block, mode + 1};
    const int partition = int(bits.read(m.partitionBits));
    const int rotation = int(bits.read(m.rotationBits));
    const int indexSelection = int(bits.read(m.indexSelectionBits));

    const int endpoints = m.subsets * 2;
    int color[6][4] = {};
    for (int c = 0; c < 3; ++c)
        for (int e = 0; e < endpoints; ++e)
            color[e][c] = int(bits.read(m.colorBits));
    if (m.alphaBits)
        for (int e = 0; e < endpoints; ++e)
            color[e][3] = int(bits.read(m.alphaBits));

    int colorBits = m.colorBits, alphaBits = m.alphaBits;
    if (m.endpointPBits) {
        for (int e = 0; e < endpoints; ++e) {
            const int p = int(bits.read(1));
            for (int c = 0; c < 4; ++c)
                color[e][c] = (color[e][c] << 1) | p;
        }
        ++colorBits;
        if (alphaBits)
            ++alphaBits;
    } else if (m.sharedPBits) {
        for (int s = 0; s < m.subsets; ++s) {
            const int p = int(bits.read(1));
            for (int e = s * 2; e < s * 2 + 2; ++e)
                for (int c = 0; c < 4; ++c)
                    color[e][c] = (color[e][c] << 1) | p;
        }
        ++colorBits;
        if (alphaBits)
            ++alphaBits;
    }
    // Ampliar a 8 bits repitiendo los bits altos
    for (int e = 0; e < endpoints; ++e) {
        for (int c = 0; c < 3; ++c)
            color[e][c] = (color[e][c] << (8 - colorBits)) | (color[e][c] >> (2 * colorBits - 8));
        color[e][3] = alphaBits ? ((color[e][3] << (8 - alphaBits)) | (color[e][3] >> (2 * alphaBits - 8))) : 255;
    }

    auto subsetOf = [&](int i) {
        if (m.subsets == 2)
            return int(kBc7Partition2[partition][i]);
        if (m.subsets == 3)
            return int(kBc7Partition3[partition][i]);
        return 0;
    };
    auto isAnchor = [&](int i) {
        if (i == 0)
            return true;
        if (m.subsets == 2)
            return i == kBc7Anchor2[partition];
        if (m.subsets == 3)
            return i == kBc7Anchor3a[partition] || i == kBc7Anchor3b[partition];
        return false;
    };

    int index1[16], index2[16] = {};
    for (int i = 0; i < 16; ++i)
        index1[i] = int(bits.read(isAnchor(i) ? m.indexBits - 1 : m.indexBits));
    if (m.indexBits2)
        for (int i = 0; i < 16; ++i)
            index2[i] = int(bits.read(i == 0 ? m.indexBits2 - 1 : m.indexBits2));

    for (int i = 0; i < 16; ++i) {
        const int s = subsetOf(i);
        const int *e0 = color[s * 2];
        const int *e1 = color[s * 2 + 1];
        int rgba[4];
        if (m.indexBits2) {
            const bool swap = indexSelection != 0;
            const int colorIndex = swap ? index2[i] : index1[i];
            const int colorIndexBits = swap ? m.indexBits2 : m.indexBits;
            const int alphaIndex = swap ? index1[i] : index2[i];
            const int alphaIndexBits = swap ? m.indexBits : m.indexBits2;
            for (int c = 0; c < 3; ++c)
                rgba[c] = bc7Interpolate(e0[c], e1[c], colorIndex, colorIndexBits);
            rgba[3] = bc7Interpolate(e0[3], e1[3], alphaIndex, alphaIndexBits);
        } else {
            for (int c = 0; c < 4; ++c)
                rgba[c] = bc7Interpolate(e0[c], e1[c], index1[i], m.indexBits);
        }
        if (rotation)
            std::swap(rgba[3], rgba[rotation - 1]);
        for (int c = 0; c < 4; ++c)
            out[i][c] = u8(rgba[c]);
    }
}

// DXGI_FORMAT que sabemos mostrar
enum Dxgi : u32 {
    DXGI_R32G32B32A32_FLOAT = 2, DXGI_R16G16B16A16_FLOAT = 10, DXGI_R16G16B16A16_UNORM = 11,
    DXGI_R32G32_FLOAT = 16, DXGI_R10G10B10A2_UNORM = 24, DXGI_R8G8B8A8_TYPELESS = 27, DXGI_R8G8B8A8_UNORM = 28,
    DXGI_R8G8B8A8_SRGB = 29, DXGI_R16G16_FLOAT = 34, DXGI_R32_FLOAT = 41, DXGI_R8G8_UNORM = 49,
    DXGI_R16_FLOAT = 54, DXGI_R16_UNORM = 56, DXGI_R8_UNORM = 61, DXGI_A8_UNORM = 65,
    DXGI_BC1_TYPELESS = 70, DXGI_BC1_UNORM = 71, DXGI_BC1_SRGB = 72, DXGI_BC2_TYPELESS = 73, DXGI_BC2_UNORM = 74,
    DXGI_BC2_SRGB = 75, DXGI_BC3_TYPELESS = 76, DXGI_BC3_UNORM = 77, DXGI_BC3_SRGB = 78, DXGI_BC4_TYPELESS = 79,
    DXGI_BC4_UNORM = 80, DXGI_BC4_SNORM = 81, DXGI_BC5_TYPELESS = 82, DXGI_BC5_UNORM = 83, DXGI_BC5_SNORM = 84,
    DXGI_B5G6R5_UNORM = 85, DXGI_B8G8R8A8_UNORM = 87, DXGI_B8G8R8X8_UNORM = 88, DXGI_B8G8R8A8_TYPELESS = 90,
    DXGI_B8G8R8A8_SRGB = 91, DXGI_B8G8R8X8_TYPELESS = 92, DXGI_B8G8R8X8_SRGB = 93,
    DXGI_BC6H_TYPELESS = 94, DXGI_BC6H_UF16 = 95, DXGI_BC6H_SF16 = 96,
    DXGI_BC7_TYPELESS = 97, DXGI_BC7_UNORM = 98, DXGI_BC7_SRGB = 99,
};

u32 fourCC(const char *s) { return u32(u8(s[0])) | (u32(u8(s[1])) << 8) | (u32(u8(s[2])) << 16) | (u32(u8(s[3])) << 24); }

// Valor de un canal según su máscara, ampliado a 8 bits
u8 maskedChannel(u32 pixel, u32 mask)
{
    if (!mask)
        return 0;
    int shift = 0;
    while (!((mask >> shift) & 1))
        ++shift;
    const u32 maxValue = mask >> shift;
    return u8(u64((pixel & mask) >> shift) * 255 / maxValue);
}

bool decodeDds(const std::vector<u8> &b, Image *image, std::string *error)
{
    if (b.size() < 128 || std::memcmp(b.data(), "DDS ", 4) != 0)
        return fail(error, "no es un archivo DDS");
    const u8 *h = b.data() + 4;
    const int height = int(le32(h + 8));
    const int width = int(le32(h + 12));
    const u8 *pf = h + 72;
    const u32 pfFlags = le32(pf + 4);
    const u32 code = le32(pf + 8);
    const u32 bitCount = le32(pf + 12);
    const u32 rMask = le32(pf + 16), gMask = le32(pf + 20), bMask = le32(pf + 24), aMask = le32(pf + 28);
    const u32 caps2 = le32(h + 108);
    std::size_t pos = 128;

    // Formato: DXGI (cabecera DX10), FourCC clásico o máscaras
    u32 dxgi = 0;
    enum class Kind { Bc1, Bc2, Bc3, Bc4, Bc4s, Bc5, Bc5s, Bc7, Bc6, Masks, Dxgi } kind = Kind::Masks;
    std::string name;
    if (pfFlags & 0x4) {
        if (code == fourCC("DX10")) {
            if (b.size() < 148)
                return fail(error, "cabecera DX10 incompleta");
            dxgi = le32(b.data() + 128);
            pos = 148;
            kind = Kind::Dxgi;
        } else if (code == fourCC("DXT1")) {
            kind = Kind::Bc1;
        } else if (code == fourCC("DXT2") || code == fourCC("DXT3")) {
            kind = Kind::Bc2;
        } else if (code == fourCC("DXT4") || code == fourCC("DXT5")) {
            kind = Kind::Bc3;
        } else if (code == fourCC("ATI1") || code == fourCC("BC4U")) {
            kind = Kind::Bc4;
        } else if (code == fourCC("BC4S")) {
            kind = Kind::Bc4s;
        } else if (code == fourCC("ATI2") || code == fourCC("BC5U")) {
            kind = Kind::Bc5;
        } else if (code == fourCC("BC5S")) {
            kind = Kind::Bc5s;
        } else if (code == 113) {
            kind = Kind::Dxgi, dxgi = DXGI_R16G16B16A16_FLOAT;
        } else if (code == 116) {
            kind = Kind::Dxgi, dxgi = DXGI_R32G32B32A32_FLOAT;
        } else if (code == 36) {
            kind = Kind::Dxgi, dxgi = DXGI_R16G16B16A16_UNORM;
        } else if (code == 111) {
            kind = Kind::Dxgi, dxgi = DXGI_R16_FLOAT;
        } else if (code == 114) {
            kind = Kind::Dxgi, dxgi = DXGI_R32_FLOAT;
        } else if (code == 112) {
            kind = Kind::Dxgi, dxgi = DXGI_R16G16_FLOAT;
        } else {
            return fail(error, "formato DDS (FourCC) no soportado");
        }
    }
    if (kind == Kind::Dxgi) {
        switch (dxgi) {
        case DXGI_BC1_TYPELESS: case DXGI_BC1_UNORM: case DXGI_BC1_SRGB: kind = Kind::Bc1; break;
        case DXGI_BC2_TYPELESS: case DXGI_BC2_UNORM: case DXGI_BC2_SRGB: kind = Kind::Bc2; break;
        case DXGI_BC3_TYPELESS: case DXGI_BC3_UNORM: case DXGI_BC3_SRGB: kind = Kind::Bc3; break;
        case DXGI_BC4_TYPELESS: case DXGI_BC4_UNORM: kind = Kind::Bc4; break;
        case DXGI_BC4_SNORM: kind = Kind::Bc4s; break;
        case DXGI_BC5_TYPELESS: case DXGI_BC5_UNORM: kind = Kind::Bc5; break;
        case DXGI_BC5_SNORM: kind = Kind::Bc5s; break;
        case DXGI_BC7_TYPELESS: case DXGI_BC7_UNORM: case DXGI_BC7_SRGB: kind = Kind::Bc7; break;
        case DXGI_BC6H_TYPELESS: case DXGI_BC6H_UF16: case DXGI_BC6H_SF16: kind = Kind::Bc6; break;
        default: break;
        }
    }
    if (kind == Kind::Bc6)
        return fail(error, "texturas DDS BC6H (HDR comprimido) no soportadas");
    if (!allocate(image, width, height, error))
        return false;
    u8 *dst = image->rgba.data();

    const bool blockCompressed = kind != Kind::Masks && kind != Kind::Dxgi;
    if (blockCompressed) {
        const std::size_t blockSize = (kind == Kind::Bc1 || kind == Kind::Bc4 || kind == Kind::Bc4s) ? 8 : 16;
        const int bw = (width + 3) / 4, bh = (height + 3) / 4;
        if (pos + std::size_t(bw) * std::size_t(bh) * blockSize > b.size())
            return fail(error, "datos DDS incompletos");
        u8 pixels[16][4];
        for (int by = 0; by < bh; ++by) {
            for (int bx = 0; bx < bw; ++bx) {
                const u8 *block = b.data() + pos + (std::size_t(by) * std::size_t(bw) + std::size_t(bx)) * blockSize;
                switch (kind) {
                case Kind::Bc1:
                    decodeBc1Color(block, pixels, true);
                    break;
                case Kind::Bc2:
                    decodeBc1Color(block + 8, pixels, false);
                    for (int i = 0; i < 16; ++i) {
                        const int a = (block[i / 2] >> ((i & 1) * 4)) & 15;
                        pixels[i][3] = u8(a * 17);
                    }
                    break;
                case Kind::Bc3: {
                    decodeBc1Color(block + 8, pixels, false);
                    u8 alpha[16];
                    decodeBc4(block, alpha, false);
                    for (int i = 0; i < 16; ++i)
                        pixels[i][3] = alpha[i];
                    break;
                }
                case Kind::Bc4:
                case Kind::Bc4s: {
                    u8 v[16];
                    decodeBc4(block, v, kind == Kind::Bc4s);
                    for (int i = 0; i < 16; ++i)
                        pixels[i][0] = pixels[i][1] = pixels[i][2] = v[i], pixels[i][3] = 255;
                    break;
                }
                case Kind::Bc5:
                case Kind::Bc5s: {
                    // Mapa de normales de dos canales: se reconstruye Z para verlo como en el motor
                    u8 r[16], g[16];
                    decodeBc4(block, r, kind == Kind::Bc5s);
                    decodeBc4(block + 8, g, kind == Kind::Bc5s);
                    for (int i = 0; i < 16; ++i) {
                        const float x = r[i] / 127.5f - 1.0f, y = g[i] / 127.5f - 1.0f;
                        const float z = std::sqrt(std::max(0.0f, 1.0f - x * x - y * y));
                        pixels[i][0] = r[i];
                        pixels[i][1] = g[i];
                        pixels[i][2] = u8(std::lround((z * 0.5f + 0.5f) * 255.0f));
                        pixels[i][3] = 255;
                    }
                    break;
                }
                case Kind::Bc7:
                    decodeBc7(block, pixels);
                    break;
                default:
                    break;
                }
                for (int i = 0; i < 16; ++i) {
                    const int x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                    if (x < width && y < height)
                        std::memcpy(dst + (std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4, pixels[i], 4);
                }
            }
        }
        static const char *names[] = {"BC1", "BC2", "BC3", "BC4", "BC4", "BC5", "BC5", "BC7"};
        name = names[int(kind)];
    } else if (kind == Kind::Dxgi) {
        // Formatos sin comprimir de DX10
        int pixelBytes = 0;
        switch (dxgi) {
        case DXGI_R32G32B32A32_FLOAT: pixelBytes = 16; name = "RGBA32F"; break;
        case DXGI_R16G16B16A16_FLOAT: pixelBytes = 8; name = "RGBA16F"; break;
        case DXGI_R16G16B16A16_UNORM: pixelBytes = 8; name = "RGBA16"; break;
        case DXGI_R32G32_FLOAT: pixelBytes = 8; name = "RG32F"; break;
        case DXGI_R10G10B10A2_UNORM: pixelBytes = 4; name = "RGB10A2"; break;
        case DXGI_R8G8B8A8_TYPELESS: case DXGI_R8G8B8A8_UNORM: case DXGI_R8G8B8A8_SRGB: pixelBytes = 4; name = "RGBA8"; break;
        case DXGI_B8G8R8A8_UNORM: case DXGI_B8G8R8A8_TYPELESS: case DXGI_B8G8R8A8_SRGB: pixelBytes = 4; name = "BGRA8"; break;
        case DXGI_B8G8R8X8_UNORM: case DXGI_B8G8R8X8_TYPELESS: case DXGI_B8G8R8X8_SRGB: pixelBytes = 4; name = "BGRX8"; break;
        case DXGI_R16G16_FLOAT: pixelBytes = 4; name = "RG16F"; break;
        case DXGI_R32_FLOAT: pixelBytes = 4; name = "R32F"; break;
        case DXGI_R8G8_UNORM: pixelBytes = 2; name = "RG8"; break;
        case DXGI_R16_FLOAT: pixelBytes = 2; name = "R16F"; break;
        case DXGI_R16_UNORM: pixelBytes = 2; name = "R16"; break;
        case DXGI_B5G6R5_UNORM: pixelBytes = 2; name = "B5G6R5"; break;
        case DXGI_R8_UNORM: pixelBytes = 1; name = "R8"; break;
        case DXGI_A8_UNORM: pixelBytes = 1; name = "A8"; break;
        default: return fail(error, "formato DXGI de DDS no soportado");
        }
        const std::size_t total = std::size_t(width) * std::size_t(height);
        if (pos + total * std::size_t(pixelBytes) > b.size())
            return fail(error, "datos DDS incompletos");
        auto f32 = [](const u8 *p) {
            float f;
            const u32 bits = le32(p);
            std::memcpy(&f, &bits, 4);
            return f;
        };
        const bool floating = name.find('F') != std::string::npos;
        for (std::size_t i = 0; i < total; ++i) {
            const u8 *p = b.data() + pos + i * std::size_t(pixelBytes);
            u8 *o = dst + i * 4;
            float c[4] = {0, 0, 0, 1};
            switch (dxgi) {
            case DXGI_R32G32B32A32_FLOAT: for (int k = 0; k < 4; ++k) c[k] = f32(p + 4 * k); break;
            case DXGI_R16G16B16A16_FLOAT: for (int k = 0; k < 4; ++k) c[k] = halfToFloat(le16(p + 2 * k)); break;
            case DXGI_R16G16B16A16_UNORM: for (int k = 0; k < 4; ++k) c[k] = le16(p + 2 * k) / 65535.0f; break;
            case DXGI_R32G32_FLOAT: c[0] = f32(p); c[1] = f32(p + 4); break;
            case DXGI_R10G10B10A2_UNORM: {
                const u32 v = le32(p);
                c[0] = (v & 1023) / 1023.0f;
                c[1] = ((v >> 10) & 1023) / 1023.0f;
                c[2] = ((v >> 20) & 1023) / 1023.0f;
                c[3] = (v >> 30) / 3.0f;
                break;
            }
            case DXGI_R16G16_FLOAT: c[0] = halfToFloat(le16(p)); c[1] = halfToFloat(le16(p + 2)); break;
            case DXGI_R32_FLOAT: c[0] = c[1] = c[2] = f32(p); break;
            case DXGI_R16_FLOAT: c[0] = c[1] = c[2] = halfToFloat(le16(p)); break;
            case DXGI_R16_UNORM: c[0] = c[1] = c[2] = le16(p) / 65535.0f; break;
            case DXGI_B5G6R5_UNORM: {
                u8 rgb[4];
                rgb565(le16(p), rgb);
                std::memcpy(o, rgb, 4);
                continue;
            }
            default: {   // 8 bits por canal
                if (pixelBytes == 4) {
                    const bool bgr = name[0] == 'B';
                    o[0] = bgr ? p[2] : p[0];
                    o[1] = p[1];
                    o[2] = bgr ? p[0] : p[2];
                    o[3] = name == "BGRX8" ? 255 : p[3];
                } else if (pixelBytes == 2) {
                    o[0] = p[0], o[1] = p[1], o[2] = 0, o[3] = 255;
                } else if (dxgi == DXGI_A8_UNORM) {
                    o[0] = o[1] = o[2] = 255, o[3] = p[0];
                } else {
                    o[0] = o[1] = o[2] = p[0], o[3] = 255;
                }
                continue;
            }
            }
            for (int k = 0; k < 3; ++k)
                o[k] = floating ? linearToSrgb8(c[k]) : unit8(c[k]);
            o[3] = unit8(c[3]);
        }
        image->highDynamicRange = floating;
    } else {
        // Sin comprimir con máscaras (RGB, luminancia o solo alfa)
        const int pixelBytes = int(bitCount / 8);
        if (pixelBytes < 1 || pixelBytes > 4)
            return fail(error, "formato DDS sin comprimir no soportado");
        const std::size_t total = std::size_t(width) * std::size_t(height);
        // El paso de fila puede llevar relleno (pitch)
        const u32 flags = le32(h + 4);
        std::size_t pitch = std::size_t(width) * std::size_t(pixelBytes);
        if ((flags & 0x8) && le32(h + 16) >= pitch)
            pitch = le32(h + 16);
        if (pos + pitch * std::size_t(height - 1) + std::size_t(width) * std::size_t(pixelBytes) > b.size())
            return fail(error, "datos DDS incompletos");
        const bool luminance = pfFlags & 0x20000;
        const bool alphaOnly = (pfFlags & 0x2) && !(pfFlags & 0x40) && !luminance;
        const bool hasAlpha = (pfFlags & 0x1) || alphaOnly;
        for (std::size_t i = 0; i < total; ++i) {
            const std::size_t y = i / std::size_t(width), x = i % std::size_t(width);
            const u8 *p = b.data() + pos + y * pitch + x * std::size_t(pixelBytes);
            u32 v = 0;
            for (int k = 0; k < pixelBytes; ++k)
                v |= u32(p[k]) << (8 * k);
            u8 *o = dst + i * 4;
            if (alphaOnly) {
                o[0] = o[1] = o[2] = 255;
            } else if (luminance) {
                o[0] = o[1] = o[2] = maskedChannel(v, rMask);
            } else {
                o[0] = maskedChannel(v, rMask);
                o[1] = maskedChannel(v, gMask);
                o[2] = maskedChannel(v, bMask);
            }
            o[3] = hasAlpha && aMask ? maskedChannel(v, aMask) : 255;
        }
        name = luminance ? "luminancia" : alphaOnly ? "alfa" : (hasAlpha ? "RGBA" : "RGB");
        name += " " + std::to_string(bitCount) + " bits";
    }
    image->description = "DDS " + name;
    if (caps2 & 0x200)
        image->description += " (cubemap: cara +X)";
    else if (caps2 & 0x200000)
        image->description += " (volumen: primera capa)";
    return true;
}

} // namespace

Format formatFor(const std::string &suffix, const unsigned char *data, std::size_t size)
{
    if (suffix == "dds")
        return Format::Dds;
    if (suffix == "tga" || suffix == "icb" || suffix == "vda" || suffix == "vst" || suffix == "tpic")
        return Format::Tga;
    if (suffix == "hdr" || suffix == "rgbe")
        return Format::Hdr;
    if (suffix == "exr")
        return Format::Exr;
    if (suffix == "psd" || suffix == "psb")
        return Format::Psd;
    if (size >= 4 && std::memcmp(data, "DDS ", 4) == 0)
        return Format::Dds;
    if (size >= 4 && le32(data) == 20000630u)
        return Format::Exr;
    if (size >= 4 && std::memcmp(data, "8BPS", 4) == 0)
        return Format::Psd;
    if (size >= 10 && (std::memcmp(data, "#?RADIANCE", 10) == 0 || std::memcmp(data, "#?RGBE", 6) == 0))
        return Format::Hdr;
    return Format::Unknown;
}

bool decode(Format format, const std::vector<unsigned char> &bytes, const Inflate &inflate, Image *image,
            std::string *error)
{
    *image = Image();
    switch (format) {
    case Format::Dds: return decodeDds(bytes, image, error);
    case Format::Tga: return decodeTga(bytes, image, error);
    case Format::Hdr: return decodeHdr(bytes, image, error);
    case Format::Exr: return decodeExr(bytes, inflate, image, error);
    case Format::Psd: return decodePsd(bytes, image, error);
    default: return fail(error, "formato de imagen desconocido");
    }
}

} // namespace ImageDecode
