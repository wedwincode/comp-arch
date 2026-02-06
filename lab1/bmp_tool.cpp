#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <algorithm>

// structures

#pragma pack(push, 1)
struct BmpFileHeader {
    uint16_t bfType;
    uint32_t bfSize;
    uint16_t bfReserved1;
    uint16_t bfReserved2;
    uint32_t bfOffBits;
};

struct BmpInfoHeader {
    uint32_t biSize;
    int32_t biWidth;
    int32_t biHeight;
    uint16_t biPlanes;
    uint16_t biBitCount;  // 8, 16, 24
    uint32_t biCompression;
    uint32_t biSizeImage;
    int32_t biXPelsPerMeter;
    int32_t biYPelsPerMeter;
    uint32_t biClrUsed;
    uint32_t biClrImportant;
};

struct BgraQuad {
    uint8_t b, g, r, a;
};
#pragma pack(pop)

struct BmpImage {
    BmpFileHeader fh{};
    BmpInfoHeader ih{};
    std::vector<BgraQuad> palette;
    std::vector<uint8_t> pixels;
    bool topDown = false;
};

// utils

static void require(bool cond, const std::string &msg) {
    if (!cond) throw std::runtime_error(msg);
}

static uint32_t rowStrideBytes(int32_t width, uint16_t bpp) {
    uint32_t bitsPerRow = static_cast<uint32_t>(width) * bpp;
    uint32_t bytesPerRow = (bitsPerRow + 7u) / 8u;
    return (bytesPerRow + 3u) & ~3u;
}

static uint16_t pack16_555(uint8_t r, uint8_t g, uint8_t b) {
    // 0rrrrrgggggbbbbb
    uint16_t r5 = static_cast<uint16_t>((r * 31u + 127u) / 255u);
    uint16_t g5 = static_cast<uint16_t>((g * 31u + 127u) / 255u);
    uint16_t b5 = static_cast<uint16_t>((b * 31u + 127u) / 255u);
    return static_cast<uint16_t>((r5 << 10) | (g5 << 5) | (b5 << 0));
}

static uint8_t toGray(uint8_t r, uint8_t g, uint8_t b) {
    return static_cast<uint8_t>((77u * r + 150u * g + 29u * b + 128u) >> 8); // round value
}

static uint8_t rgbToIdx332(uint8_t r, uint8_t g, uint8_t b) {
    // map to 3-3-2 bits
    auto r3 = static_cast<uint8_t>((r * 7 + 127) / 255);
    auto g3 = static_cast<uint8_t>((g * 7 + 127) / 255);
    auto b2 = static_cast<uint8_t>((b * 3 + 127) / 255);
    return static_cast<uint8_t>((r3 << 5) | (g3 << 2) | b2);
}

static uint8_t expand5to8(uint16_t v5) {
    return static_cast<uint8_t>((v5 * 255u + 15u) / 31u);
}

static void decodeBgrFrom16_555(uint16_t px, uint8_t &b, uint8_t &g, uint8_t &r) {
    // 0rrrrrgggggbbbbb
    uint16_t r5 = (px >> 10) & 31u;
    uint16_t g5 = (px >> 5) & 31u;
    uint16_t b5 = (px >> 0) & 31u;
    r = expand5to8(r5);
    g = expand5to8(g5);
    b = expand5to8(b5);
}

static void getBgrAt(const BmpImage& img, int32_t x, int32_t y, uint8_t& b, uint8_t& g, uint8_t& r) {
    int32_t w = img.ih.biWidth;
    require(x >= 0 && x < w, "x out of range");

    if (img.ih.biBitCount == 24) {
        uint32_t rowBytes = static_cast<uint32_t>(w) * 3u;
        const uint8_t* row = &img.pixels[static_cast<size_t>(y) * rowBytes];
        b = row[x * 3 + 0];
        g = row[x * 3 + 1];
        r = row[x * 3 + 2];
        return;
    }

    if (img.ih.biBitCount == 16) {
        uint32_t rowBytes = static_cast<uint32_t>(w) * 2u;
        const uint8_t* row = &img.pixels[static_cast<size_t>(y) * rowBytes];
        const auto* src16 = reinterpret_cast<const uint16_t*>(row);
        decodeBgrFrom16_555(src16[x], b, g, r);
        return;
    }

    if (img.ih.biBitCount == 8) {
        require(!img.palette.empty(), "missing palette in 8bpp bmp");
        const uint8_t* row = &img.pixels[static_cast<size_t>(y) * static_cast<size_t>(w)];
        uint8_t idx = row[x];
        require(idx < img.palette.size(), "palette index out of range");
        BgraQuad q = img.palette[idx];
        b = q.b;
        g = q.g;
        r = q.r;
        return;
    }

    require(false, "unsupported bpp");
}

// load and save methods

static BmpImage loadBmp(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    require(in.good(), "cannot open input file: " + path);

    BmpImage img;
    in.read(reinterpret_cast<char *>(&img.fh), sizeof(img.fh));
    in.read(reinterpret_cast<char *>(&img.ih), sizeof(img.ih));
    require(in.good(), "failed reading bmp headers");

    require(img.fh.bfType == 0x4D42, "not a bmp file (missing BM signature)");
    require(img.ih.biSize == 40, "unsupported bmp header size (expected BITMAPINFOHEADER=40)");
    require(img.ih.biPlanes == 1, "invalid bmp planes (expected 1)");
    require(img.ih.biCompression == 0, "unsupported compression (only BI_RGB uncompressed supported)");
    require(img.ih.biBitCount == 8 || img.ih.biBitCount == 16 || img.ih.biBitCount == 24,
            "unsupported bpp (only 8, 16 or 24)");

    img.topDown = (img.ih.biHeight < 0);
    int32_t width = img.ih.biWidth;
    int32_t heightAbs = std::abs(img.ih.biHeight);

    require(width > 0 && heightAbs > 0, "invalid image dimensions");

    if (img.ih.biBitCount == 8) {
        uint32_t colors = img.ih.biClrUsed ? img.ih.biClrUsed : 256u;
        img.palette.resize(colors);
        in.read(reinterpret_cast<char *>(img.palette.data()), colors * sizeof(BgraQuad));
        require(in.good(), "failed reading palette");
    }

    in.seekg(static_cast<std::streamoff>(img.fh.bfOffBits), std::ios::beg);
    require(in.good(), "failed seeking to pixel data");

    uint32_t stride = rowStrideBytes(width, img.ih.biBitCount);
    uint32_t bytesPerRowNoPad = (static_cast<uint32_t>(width) * img.ih.biBitCount) / 8u;

    img.pixels.resize(static_cast<size_t>(bytesPerRowNoPad) * heightAbs);

    std::vector<uint8_t> row(stride);

    for (int32_t y = 0; y < heightAbs; ++y) {
        in.read(reinterpret_cast<char *>(row.data()), stride);
        require(in.good(), "failed reading pixel rows");

        int32_t dstY = img.topDown ? y : (heightAbs - 1 - y);
        std::copy(row.begin(), row.begin() + bytesPerRowNoPad,
                  img.pixels.begin() + static_cast<size_t>(dstY) * bytesPerRowNoPad);
    }

    return img;
}

static void saveBmp8Indexed(const std::string &path, int32_t width, int32_t height,
                            const std::vector<uint8_t> &idxTopDown,
                            const std::vector<BgraQuad> &palette) {
    require(width > 0 && height > 0, "invalid output dimensions");
    require(static_cast<int64_t>(idxTopDown.size()) == static_cast<int64_t>(width) * height,
            "invalid index buffer size");
    require(!palette.empty() && palette.size() <= 256, "palette must be 1..256 entries");

    BmpFileHeader fh{};
    BmpInfoHeader ih{};

    ih.biSize = 40;
    ih.biWidth = width;
    ih.biHeight = height;
    ih.biPlanes = 1;
    ih.biBitCount = 8;
    ih.biCompression = 0;
    ih.biClrUsed = static_cast<uint32_t>(palette.size());
    ih.biClrImportant = static_cast<uint32_t>(palette.size());

    uint32_t stride = rowStrideBytes(width, 8);
    auto bytesPerRowNoPad = static_cast<uint32_t>(width);
    ih.biSizeImage = stride * static_cast<uint32_t>(height);

    uint32_t paletteBytes = static_cast<uint32_t>(palette.size()) * sizeof(BgraQuad);

    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(BmpFileHeader) + sizeof(BmpInfoHeader) + paletteBytes;
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;

    std::ofstream out(path, std::ios::binary);
    require(out.good(), "cannot open output file: " + path);

    out.write(reinterpret_cast<const char *>(&fh), sizeof(fh));
    out.write(reinterpret_cast<const char *>(&ih), sizeof(ih));

    out.write(reinterpret_cast<const char *>(palette.data()), paletteBytes);

    std::vector<uint8_t> pad(stride - bytesPerRowNoPad, 0);

    for (int32_t y = height - 1; y >= 0; --y) {
        const uint8_t *rowPtr = &idxTopDown[static_cast<size_t>(y) * static_cast<size_t>(width)];
        out.write(reinterpret_cast<const char *>(rowPtr), bytesPerRowNoPad);
        if (!pad.empty())
            out.write(reinterpret_cast<const char *>(pad.data()), pad.size());
    }

    require(out.good(), "failed writing output bmp");
}

static void saveBmp8BW(const std::string &path, int32_t width, int32_t height,
                       const std::vector<uint8_t> &idxTopDown01) {
    std::vector<BgraQuad> pal(2);
    pal[0] = BgraQuad{0, 0, 0, 0};
    pal[1] = BgraQuad{255, 255, 255, 0};
    saveBmp8Indexed(path, width, height, idxTopDown01, pal);
}

static void saveBmp8With332Palette(const std::string &path, int32_t width, int32_t height,
                                   const std::vector<uint8_t> &idxTopDown) {
    require(width > 0 && height > 0, "invalid output dimensions");
    require(static_cast<int64_t>(idxTopDown.size()) == static_cast<int64_t>(width) * height,
            "invalid index buffer size");

    BmpFileHeader fh{};
    BmpInfoHeader ih{};

    ih.biSize = 40;
    ih.biWidth = width;
    ih.biHeight = height;
    ih.biPlanes = 1;
    ih.biBitCount = 8;
    ih.biCompression = 0;
    ih.biClrUsed = 256;
    ih.biClrImportant = 256;

    uint32_t stride = rowStrideBytes(width, 8);
    auto bytesPerRowNoPad = static_cast<uint32_t>(width);
    ih.biSizeImage = stride * static_cast<uint32_t>(height);

    uint32_t paletteBytes = 256u * sizeof(BgraQuad);

    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(BmpFileHeader) + sizeof(BmpInfoHeader) + paletteBytes;
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;

    std::ofstream out(path, std::ios::binary);
    require(out.good(), "cannot open output file: " + path);

    out.write(reinterpret_cast<const char *>(&fh), sizeof(fh));
    out.write(reinterpret_cast<const char *>(&ih), sizeof(ih));

    // rgb 3-3-2 palette
    for (int i = 0; i < 256; ++i) {
        int r3 = (i >> 5) & 7;
        int g3 = (i >> 2) & 7;
        int b2 = (i >> 0) & 3;

        BgraQuad q{};
        q.r = static_cast<uint8_t>(r3 * 255 / 7);
        q.g = static_cast<uint8_t>(g3 * 255 / 7);
        q.b = static_cast<uint8_t>(b2 * 255 / 3);
        q.a = 0;
        out.write(reinterpret_cast<const char *>(&q), sizeof(q));
    }

    std::vector<uint8_t> pad(stride - bytesPerRowNoPad, 0);

    for (int32_t y = height - 1; y >= 0; --y) {
        const uint8_t *rowPtr = &idxTopDown[static_cast<size_t>(y) * bytesPerRowNoPad];
        out.write(reinterpret_cast<const char *>(rowPtr), bytesPerRowNoPad);
        if (!pad.empty())
            out.write(reinterpret_cast<const char *>(pad.data()), pad.size());
    }

    require(out.good(), "failed writing output bmp");
}

static void saveBmp16_555(const std::string &path, int32_t width, int32_t height,
                          const std::vector<uint16_t> &pxTopDown) {
    require(width > 0 && height > 0, "invalid output dimensions");
    require(static_cast<int64_t>(pxTopDown.size()) == static_cast<int64_t>(width) * height,
            "invalid 16bpp buffer size");

    BmpFileHeader fh{};
    BmpInfoHeader ih{};

    ih.biSize = 40;
    ih.biWidth = width;
    ih.biHeight = height;
    ih.biPlanes = 1;
    ih.biBitCount = 16;
    ih.biCompression = 0;

    uint32_t stride = rowStrideBytes(width, 16);
    uint32_t bytesPerRowNoPad = static_cast<uint32_t>(width) * 2u;
    ih.biSizeImage = stride * static_cast<uint32_t>(height);

    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(BmpFileHeader) + sizeof(BmpInfoHeader);
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;

    std::ofstream out(path, std::ios::binary);
    require(out.good(), "cannot open output file: " + path);

    out.write(reinterpret_cast<const char *>(&fh), sizeof(fh));
    out.write(reinterpret_cast<const char *>(&ih), sizeof(ih));

    std::vector<uint8_t> pad(stride - bytesPerRowNoPad, 0);

    for (int32_t y = height - 1; y >= 0; --y) {
        const uint16_t *rowPtr = &pxTopDown[static_cast<size_t>(y) * static_cast<size_t>(width)];
        out.write(reinterpret_cast<const char *>(rowPtr), bytesPerRowNoPad);
        if (!pad.empty())
            out.write(reinterpret_cast<const char *>(pad.data()), pad.size());
    }

    require(out.good(), "failed writing output bmp");
}

static void saveBmp24(const std::string &path, int32_t width, int32_t height, const std::vector<uint8_t> &bgrTopDown) {
    require(width > 0 && height > 0, "invalid output dimensions");
    require(static_cast<int64_t>(bgrTopDown.size()) ==
            static_cast<int64_t>(width) * height * 3,
            "invalid bgr buffer size");

    BmpFileHeader fh{};
    BmpInfoHeader ih{};

    ih.biSize = 40;
    ih.biWidth = width;
    ih.biHeight = height; // bottom-up in file writing
    ih.biPlanes = 1;
    ih.biBitCount = 24;
    ih.biCompression = 0;

    uint32_t stride = rowStrideBytes(width, 24);
    uint32_t bytesPerRowNoPad = static_cast<uint32_t>(width) * 3u;
    ih.biSizeImage = stride * static_cast<uint32_t>(height);

    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(BmpFileHeader) + sizeof(BmpInfoHeader);
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;

    std::ofstream out(path, std::ios::binary);
    require(out.good(), "cannot open output file: " + path);

    out.write(reinterpret_cast<const char *>(&fh), sizeof(fh));
    out.write(reinterpret_cast<const char *>(&ih), sizeof(ih));

    std::vector<uint8_t> pad(stride - bytesPerRowNoPad, 0);

    // write bottom-up
    for (int32_t y = height - 1; y >= 0; --y) {
        const uint8_t *rowPtr = &bgrTopDown[static_cast<size_t>(y) *
                                            bytesPerRowNoPad];
        out.write(reinterpret_cast<const char *>(rowPtr), bytesPerRowNoPad);
        if (!pad.empty())
            out.write(reinterpret_cast<const char *>(pad.data()), pad.size());
    }

    require(out.good(), "failed writing output bmp");
}

// cmd and in-out

static void cmdInfo(const std::string &inPath) {
    BmpImage img = loadBmp(inPath);
    int32_t width = img.ih.biWidth;
    int32_t heightAbs = std::abs(img.ih.biHeight);
    std::cout << "width: " << width << "\n";
    std::cout << "height: " << heightAbs << "\n";
    std::cout << "bpp: " << img.ih.biBitCount << "\n";
}

static void cmdBinarize(const std::string &inPath, const std::string &outPath, int threshold) {
    require(threshold >= 0 && threshold <= 255, "threshold must be 0..255");

    BmpImage img = loadBmp(inPath);
    int32_t w = img.ih.biWidth;
    int32_t h = std::abs(img.ih.biHeight);
    uint16_t bpp = img.ih.biBitCount;

    if (bpp == 24) {
        std::vector<uint8_t> outBgr(static_cast<size_t>(w) * h * 3);
        uint32_t rowBytes = static_cast<uint32_t>(w) * 3u;

        for (int32_t y = 0; y < h; ++y) {
            uint8_t* dst = &outBgr[static_cast<size_t>(y) * rowBytes];
            for (int32_t x = 0; x < w; ++x) {
                uint8_t b, g, r;
                getBgrAt(img, x, y, b, g, r);
                uint8_t v = (toGray(r, g, b) >= threshold) ? 255u : 0u;
                dst[x * 3 + 0] = v;
                dst[x * 3 + 1] = v;
                dst[x * 3 + 2] = v;
            }
        }

        saveBmp24(outPath, w, h, outBgr);
        return;
    }

    if (bpp == 16) {
        std::vector<uint16_t> out16(static_cast<size_t>(w) * h);

        for (int32_t y = 0; y < h; ++y) {
            uint16_t* dst = &out16[static_cast<size_t>(y) * static_cast<size_t>(w)];
            for (int32_t x = 0; x < w; ++x) {
                uint8_t b, g, r;
                getBgrAt(img, x, y, b, g, r);
                uint8_t v = (toGray(r, g, b) >= threshold) ? 255u : 0u;
                dst[x] = pack16_555(v, v, v);
            }
        }

        saveBmp16_555(outPath, w, h, out16);
        return;
    }

    if (bpp == 8) {
        std::vector<uint8_t> outIdx(static_cast<size_t>(w) * h);

        for (int32_t y = 0; y < h; ++y) {
            uint8_t* dst = &outIdx[static_cast<size_t>(y) * static_cast<size_t>(w)];
            for (int32_t x = 0; x < w; ++x) {
                uint8_t b, g, r;
                getBgrAt(img, x, y, b, g, r);
                dst[x] = (toGray(r, g, b) >= threshold) ? 1u : 0u;
            }
        }

        saveBmp8BW(outPath, w, h, outIdx);
        return;
    }

    require(false, "unsupported input bpp for binarize");
}

static void cmdConvertTo8(const std::string &inPath, const std::string &outPath) {
    BmpImage img = loadBmp(inPath);
    int32_t w = img.ih.biWidth;
    int32_t h = std::abs(img.ih.biHeight);

    require(img.ih.biBitCount == 16 || img.ih.biBitCount == 24, "unsupported input bpp for convert");

    std::vector<uint8_t> outIdx(static_cast<size_t>(w) * h);

    for (int32_t y = 0; y < h; ++y) {
        uint8_t* dst = &outIdx[static_cast<size_t>(y) * static_cast<size_t>(w)];
        for (int32_t x = 0; x < w; ++x) {
            uint8_t b, g, r;
            getBgrAt(img, x, y, b, g, r);
            dst[x] = rgbToIdx332(r, g, b);
        }
    }

    saveBmp8With332Palette(outPath, w, h, outIdx);
}

static void printUsage() {
    std::cout
            << "usage:\n"
            << "  bmp_tool info <input.bmp>\n"
            << "  bmp_tool bin <input.bmp> <output.bmp> <threshold 0..255>\n"
            << "  bmp_tool convertTo8 <input.bmp> <output.bmp>\n";
}

int main(int argc, char **argv) {
    try {
        if (argc < 3) {
            printUsage();
            return 1;
        }

        std::string cmd = argv[1];

        if (cmd == "info") {
            require(argc == 3, "invalid args for info");
            cmdInfo(argv[2]);
            return 0;
        }

        if (cmd == "bin") {
            require(argc == 5, "invalid args for bin");
            int thr = std::stoi(argv[4]);
            cmdBinarize(argv[2], argv[3], thr);
            return 0;
        }

        if (cmd == "convertTo8") {
            require(argc == 4, "invalid args for convert");
            cmdConvertTo8(argv[2], argv[3]);
            return 0;
        }

        throw std::runtime_error("unknown command");
    } catch (const std::exception &e) {
        std::cerr << "error: " << e.what() << "\n";
        return 2;
    }
}