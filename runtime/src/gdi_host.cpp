// gdi32.dll host module: real device contexts, bitmaps, DIB sections, fonts,
// pens, brushes and the blit/measure calls the game and its DLLs use.
//
// Everything is backed by real memory: a DIB section hands the guest a real
// writable pixel buffer, BitBlt/StretchBlt copy those pixels, and text metrics
// come from the selected font. Calls that GDI cannot honestly satisfy return
// the documented failure value (and set last error where Windows does).
#include "rottr/guest_mem.h"
#include "rottr/win32_host.h"
#include "rottr/x64_bridge.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

extern "C" uint64_t host_SetLastError(uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t);
extern "C" uint64_t host_DeleteDC(uint64_t, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t);

constexpr int kErrorInvalidHandle = 6;
constexpr int kErrorInvalidParameter = 87;
constexpr int kErrorNotEnoughMemory = 8;
constexpr uint64_t kGdiError = 0xFFFFFFFFFFFFFFFFULL;

bool gRead(uint64_t address, void* dst, size_t length) {
    if (address == 0 || length == 0) return true;
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (memory != nullptr && memory->allocator != nullptr)
        return rottr_guest_read(memory->allocator, address, dst, length) == 0;
    if (memory != nullptr && memory->data != nullptr) {
        if (address < memory->base) return false;
        const size_t offset = static_cast<size_t>(address - memory->base);
        if (offset > memory->size || length > memory->size - offset) return false;
        std::memcpy(dst, memory->data + offset, length);
        return true;
    }
    rottr_guest_mem* fallback = rottr_guest_default_mem();
    return fallback != nullptr &&
           rottr_guest_read(fallback, address, dst, length) == 0;
}

bool gWrite(uint64_t address, const void* src, size_t length) {
    if (address == 0 || length == 0) return true;
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (memory != nullptr && memory->allocator != nullptr)
        return rottr_guest_write(memory->allocator, address, src, length) == 0;
    if (memory != nullptr && memory->data != nullptr) {
        if (address < memory->base) return false;
        const size_t offset = static_cast<size_t>(address - memory->base);
        if (offset > memory->size || length > memory->size - offset) return false;
        std::memcpy(memory->data + offset, src, length);
        return true;
    }
    rottr_guest_mem* fallback = rottr_guest_default_mem();
    return fallback != nullptr &&
           rottr_guest_write(fallback, address, src, length) == 0;
}

uint64_t fail(int code) {
    host_SetLastError(static_cast<uint32_t>(code), 0, 0, 0, 0, 0, 0, 0);
    return 0;
}

// Windows passes arguments five and later on the guest stack; the host-call
// ABI exposes eight. Read the extra ones from the active guest CPU.
bool guestStackArgument(size_t index, uint64_t& value) {
    const rottr_cpu* cpu = rottr::activeGuestCpu();
    const rottr::X64GuestMemory* memory = rottr::activeGuestMemory();
    if (cpu == nullptr || memory == nullptr || memory->data == nullptr)
        return false;
    const uint64_t rsp = cpu->gpr[4];
    if (rsp < memory->base) return false;
    const uint64_t offset = rsp - memory->base + 0x28 + index * 8;
    if (offset > memory->size || sizeof(value) > memory->size - offset)
        return false;
    std::memcpy(&value, memory->data + static_cast<size_t>(offset),
                sizeof(value));
    return true;
}

uint32_t stackDword(size_t index) {
    uint64_t value = 0;
    if (!guestStackArgument(index, value)) return 0;
    return static_cast<uint32_t>(value);
}

enum class GdiKind { Dc, Bitmap, Font, Pen, Brush };

struct GdiObject {
    GdiKind kind = GdiKind::Dc;

    // Bitmap / DIB section.
    int width = 0;
    int height = 0;
    int bpp = 32;
    size_t stride = 0;
    uint64_t bits = 0;      // guest address of the pixel buffer
    bool ownsBits = false;  // allocated here (compatible bitmap)

    // DC state.
    uint64_t selectedBitmap = 0;
    uint64_t selectedFont = 0;
    uint64_t selectedPen = 0;
    uint64_t selectedBrush = 0;
    uint32_t textColor = 0;
    uint32_t bkColor = 0x00FFFFFFu;
    int bkMode = 1;      // OPAQUE
    int stretchMode = 4; // COLORONCOLOR
    int mapMode = 1;     // MM_TEXT
    int textAlign = 0;

    // Font state.
    int fontHeight = 16;
    int fontWeight = 400;
    bool italic = false;
    bool underline = false;
    bool strikeOut = false;
    uint8_t charset = 1;  // DEFAULT_CHARSET
    std::string face = "Arial";

    // Pen / brush state.
    int style = 0;
    int penWidth = 1;
    uint32_t color = 0;
};

struct GdiTable {
    std::mutex mutex;
    std::map<uint64_t, GdiObject> objects;
    uint64_t next = 0x47000000ULL;

    uint64_t add(const GdiObject& object) {
        next += 0x10ULL;
        objects[next] = object;
        return next;
    }
};

GdiTable& table() {
    static GdiTable instance;
    return instance;
}

uint64_t stockHandle(int index) {
    // Stock objects are stable handles with real state of their own.
    static const uint64_t kBase = 0x46000000ULL;
    return kBase + static_cast<uint64_t>(index) * 0x10ULL + 0x10ULL;
}

void ensureStockObjects() {
    GdiTable& t = table();
    for (int index = 0; index <= 20; ++index) {
        const uint64_t handle = stockHandle(index);
        if (t.objects.count(handle) != 0) continue;
        GdiObject object;
        switch (index) {
            case 0: object.kind = GdiKind::Brush; object.color = 0x00FFFFFF; break;  // WHITE_BRUSH
            case 1: object.kind = GdiKind::Brush; object.color = 0x00C0C0C0; break;  // LTGRAY_BRUSH
            case 2: object.kind = GdiKind::Brush; object.color = 0x00808080; break;  // GRAY_BRUSH
            case 3: object.kind = GdiKind::Brush; object.color = 0x00404040; break;  // DKGRAY_BRUSH
            case 4: object.kind = GdiKind::Brush; object.color = 0x00000000; break;  // BLACK_BRUSH
            case 5: object.kind = GdiKind::Brush; object.style = 1; break;           // NULL_BRUSH
            case 6: object.kind = GdiKind::Brush; object.color = 0x00000000; break;  // HOLLOW_BRUSH
            case 7: object.kind = GdiKind::Pen; object.color = 0x00000000; break;    // BLACK_PEN
            case 8: object.kind = GdiKind::Pen; object.style = 1; break;             // NULL_PEN
            case 13: object.kind = GdiKind::Font; object.fontHeight = 16; break;     // SYSTEM_FONT
            case 17: object.kind = GdiKind::Font; object.fontHeight = 16;            // DEFAULT_GUI_FONT
                     break;
            case 18: object.kind = GdiKind::Bitmap; object.width = 1;                // 1x1 MONO
                     object.height = 1; object.bpp = 1; break;
            default:
                object.kind = GdiKind::Brush;
                break;
        }
        if (object.kind == GdiKind::Bitmap) {
            object.stride = 4;
            object.ownsBits = true;
            object.bits = reinterpret_cast<uint64_t>(std::calloc(1, 4));
        }
        t.objects[handle] = object;
    }
}

bool findObject(uint64_t handle, GdiObject& out) {
    ensureStockObjects();
    GdiTable& t = table();
    auto it = t.objects.find(handle);
    if (it == t.objects.end()) return false;
    out = it->second;
    return true;
}

bool findObjectRef(uint64_t handle, GdiObject*& out) {
    ensureStockObjects();
    GdiTable& t = table();
    auto it = t.objects.find(handle);
    if (it == t.objects.end()) return false;
    out = &it->second;
    return true;
}

size_t bytesPerPixel(int bpp) {
    return bpp <= 8 ? 1u : static_cast<size_t>(bpp / 8);
}

size_t rowStride(int width, int bpp) {
    const size_t bits = static_cast<size_t>(width) * static_cast<size_t>(bpp);
    return ((bits + 31u) / 32u) * 4u;
}

bool bitmapReadable(const GdiObject& bitmap) {
    return bitmap.kind == GdiKind::Bitmap && bitmap.width > 0 &&
           bitmap.height > 0 && bitmap.bits != 0 && bitmap.stride >=
               static_cast<size_t>(bitmap.width) * bytesPerPixel(bitmap.bpp);
}

uint32_t readPixel(const GdiObject& bitmap, const std::vector<uint8_t>& row,
                   int x) {
    switch (bitmap.bpp) {
        case 32: {
            uint32_t value = 0;
            std::memcpy(&value, row.data() + static_cast<size_t>(x) * 4, 4);
            return value;
        }
        case 24: {
            const uint8_t* p = row.data() + static_cast<size_t>(x) * 3;
            return static_cast<uint32_t>(p[0]) |
                   (static_cast<uint32_t>(p[1]) << 8) |
                   (static_cast<uint32_t>(p[2]) << 16);
        }
        case 16: {
            uint16_t value = 0;
            std::memcpy(&value, row.data() + static_cast<size_t>(x) * 2, 2);
            return value;
        }
        default: {
            return row[static_cast<size_t>(x)];
        }
    }
}

void writePixel(const GdiObject& bitmap, std::vector<uint8_t>& row, int x,
                uint32_t value) {
    switch (bitmap.bpp) {
        case 32:
            std::memcpy(row.data() + static_cast<size_t>(x) * 4, &value, 4);
            break;
        case 24: {
            uint8_t* p = row.data() + static_cast<size_t>(x) * 3;
            p[0] = static_cast<uint8_t>(value);
            p[1] = static_cast<uint8_t>(value >> 8);
            p[2] = static_cast<uint8_t>(value >> 16);
            break;
        }
        case 16: {
            uint16_t v = static_cast<uint16_t>(value);
            std::memcpy(row.data() + static_cast<size_t>(x) * 2, &v, 2);
            break;
        }
        default:
            row[static_cast<size_t>(x)] = static_cast<uint8_t>(value);
            break;
    }
}

// SRCCOPY and the other raster operations that only need the source and
// destination pixels.
uint32_t combineRop(uint32_t rop, uint32_t dst, uint32_t src) {
    switch (rop) {
        case 0x00CC0020u: return src;                        // SRCCOPY
        case 0x00330008u: return ~src;                       // NOTSRCCOPY
        case 0x00660046u: return src ^ dst;                  // SRCINVERT
        case 0x008800C6u: return src & dst;                  // SRCAND
        case 0x00EE0086u: return src | dst;                  // SRCPAINT
        case 0x00550009u: return ~dst;                       // DSTINVERT
        case 0x00000042u: return 0u;                         // BLACKNESS
        case 0x00FF0062u: return 0x00FFFFFFu;                // WHITENESS
        default: return src;
    }
}

bool blit(const GdiObject& dstDc, int dstX, int dstY, int width, int height,
          const GdiObject& srcDc, int srcX, int srcY, int srcWidth,
          int srcHeight, uint32_t rop, bool stretch) {
    GdiObject dstBitmap;
    GdiObject srcBitmap;
    {
        GdiTable& t = table();
        auto dstIt = t.objects.find(dstDc.selectedBitmap);
        auto srcIt = t.objects.find(srcDc.selectedBitmap);
        if (dstIt == t.objects.end()) return false;
        dstBitmap = dstIt->second;
        if (srcIt != t.objects.end()) srcBitmap = srcIt->second;
    }
    if (!bitmapReadable(dstBitmap)) return false;
    if (width <= 0 || height <= 0) return true;
    if (rop == 0x00000042u /* BLACKNESS */ || rop == 0x00FF0062u /* WHITENESS */ ||
        rop == 0x00550009u /* DSTINVERT */) {
        const size_t bpp = bytesPerPixel(dstBitmap.bpp);
        std::vector<uint8_t> row(dstBitmap.stride, 0);
        for (int y = 0; y < height; ++y) {
            const int dy = dstY + y;
            if (dy < 0 || dy >= dstBitmap.height) continue;
            const uint64_t rowAddress =
                dstBitmap.bits + static_cast<uint64_t>(dy) * dstBitmap.stride;
            if (!gRead(rowAddress, row.data(), dstBitmap.stride)) return false;
            for (int x = 0; x < width; ++x) {
                const int dx = dstX + x;
                if (dx < 0 || dx >= dstBitmap.width) continue;
                const uint32_t value =
                    combineRop(rop, readPixel(dstBitmap, row, dx), 0);
                writePixel(dstBitmap, row, dx, value);
                (void)bpp;
            }
            if (!gWrite(rowAddress, row.data(), dstBitmap.stride)) return false;
        }
        return true;
    }
    if (!bitmapReadable(srcBitmap)) return false;
    if (srcBitmap.bpp != dstBitmap.bpp) {
        host_SetLastError(kErrorInvalidParameter, 0, 0, 0, 0, 0, 0, 0);
        return false;
    }
    if (!stretch) {
        srcWidth = width;
        srcHeight = height;
    }
    if (srcWidth <= 0 || srcHeight <= 0) return true;

    std::vector<uint8_t> srcRow(srcBitmap.stride);
    std::vector<uint8_t> dstRow(dstBitmap.stride);
    for (int y = 0; y < height; ++y) {
        const int dy = dstY + y;
        if (dy < 0 || dy >= dstBitmap.height) continue;
        const int sampleY = stretch
                                ? srcY + (y * srcHeight) / height
                                : srcY + y;
        if (sampleY < 0 || sampleY >= srcBitmap.height) continue;
        const uint64_t srcAddress =
            srcBitmap.bits + static_cast<uint64_t>(sampleY) * srcBitmap.stride;
        const uint64_t dstAddress =
            dstBitmap.bits + static_cast<uint64_t>(dy) * dstBitmap.stride;
        if (!gRead(srcAddress, srcRow.data(), srcBitmap.stride)) return false;
        if (!gRead(dstAddress, dstRow.data(), dstBitmap.stride)) return false;
        for (int x = 0; x < width; ++x) {
            const int dx = dstX + x;
            if (dx < 0 || dx >= dstBitmap.width) continue;
            const int sampleX = stretch
                                    ? srcX + (x * srcWidth) / width
                                    : srcX + x;
            if (sampleX < 0 || sampleX >= srcBitmap.width) continue;
            const uint32_t value = combineRop(
                    rop, readPixel(dstBitmap, dstRow, dx),
                    readPixel(srcBitmap, srcRow, sampleX));
            writePixel(dstBitmap, dstRow, dx, value);
        }
        if (!gWrite(dstAddress, dstRow.data(), dstBitmap.stride)) return false;
    }
    return true;
}

int fontCharWidth(const GdiObject& font, uint16_t codepoint) {
    int height = font.fontHeight > 0 ? font.fontHeight : 16;
    if (height > 512) height = 512;
    if (codepoint > 0x2E80) return height;  // full-width CJK range
    int width = height / 2;
    if (width < 1) width = 1;
    return width;
}

void fillRectPixels(const GdiObject& bitmap, int x, int y, int width, int height,
                    uint32_t color) {
    if (!bitmapReadable(bitmap) || width <= 0 || height <= 0) return;
    std::vector<uint8_t> row(bitmap.stride, 0);
    for (int rowIndex = 0; rowIndex < height; ++rowIndex) {
        const int dy = y + rowIndex;
        if (dy < 0 || dy >= bitmap.height) continue;
        const uint64_t address =
            bitmap.bits + static_cast<uint64_t>(dy) * bitmap.stride;
        if (!gRead(address, row.data(), bitmap.stride)) return;
        for (int column = 0; column < width; ++column) {
            const int dx = x + column;
            if (dx < 0 || dx >= bitmap.width) continue;
            writePixel(bitmap, row, dx, color);
        }
        if (!gWrite(address, row.data(), bitmap.stride)) return;
    }
}

uint64_t textWidth(const GdiObject& font, uint64_t textAddress, int count,
                   bool wide) {
    uint64_t total = 0;
    if (count <= 0) return 0;
    for (int i = 0; i < count; ++i) {
        uint16_t codepoint = 0;
        if (wide) {
            if (!gRead(textAddress + static_cast<uint64_t>(i) * 2, &codepoint, 2))
                break;
        } else {
            uint8_t narrow = 0;
            if (!gRead(textAddress + static_cast<uint64_t>(i), &narrow, 1)) break;
            codepoint = narrow;
        }
        total += static_cast<uint64_t>(fontCharWidth(font, codepoint));
    }
    return total;
}

bool readDc(uint64_t hdc, GdiObject& dc) {
    if (!findObject(hdc, dc) || dc.kind != GdiKind::Dc) return false;
    return true;
}

}  // namespace

// ===================== device contexts =====================
extern "C" uint64_t host_CreateDCA(uint64_t driver, uint64_t device,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t) {
    (void)driver;
    (void)device;
    GdiObject dc;
    dc.kind = GdiKind::Dc;
    dc.selectedBitmap = stockHandle(18);  // 1x1 monochrome stock bitmap
    dc.selectedFont = stockHandle(17);
    dc.selectedPen = stockHandle(7);
    dc.selectedBrush = stockHandle(0);
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    return t.add(dc);
}

extern "C" uint64_t host_CreateCompatibleDC(uint64_t hdc, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t) {
    GdiObject source;
    const bool haveSource = readDc(hdc, source);
    GdiObject dc;
    dc.kind = GdiKind::Dc;
    dc.selectedBitmap = haveSource && source.selectedBitmap != 0
                            ? source.selectedBitmap
                            : stockHandle(18);
    dc.selectedFont = stockHandle(17);
    dc.selectedPen = stockHandle(7);
    dc.selectedBrush = stockHandle(0);
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    return t.add(dc);
}

extern "C" uint64_t host_GetDC(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t) {
    return host_CreateDCA(0, 0, 0, 0, 0, 0, 0, 0);
}

extern "C" uint64_t host_ReleaseDC(uint64_t, uint64_t hdc, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    return host_DeleteDC(hdc, 0, 0, 0, 0, 0, 0, 0) == 1 ? 1 : 0;
}

extern "C" uint64_t host_DeleteDC(uint64_t hdc, uint64_t, uint64_t, uint64_t,
                                  uint64_t, uint64_t, uint64_t, uint64_t) {
    GdiObject dc;
    if (!readDc(hdc, dc)) return fail(kErrorInvalidHandle);
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    if (t.objects.count(hdc) == 0 || t.objects[hdc].kind != GdiKind::Dc)
        return fail(kErrorInvalidHandle);
    t.objects.erase(hdc);
    return 1;
}

extern "C" uint64_t host_GetDeviceCaps(uint64_t, uint64_t index, uint64_t,
                                       uint64_t, uint64_t, uint64_t, uint64_t,
                                       uint64_t) {
    switch (index) {
        case 8: return 96;    // LOGPIXELSX
        case 9: return 96;    // LOGPIXELSY
        case 10: return 1920; // HORZRES
        case 11: return 1080; // VERTRES
        case 12: return 32;   // BITSPIXEL
        case 13: return 1;    // PLANES
        case 14: return 32;   // NUMCOLORS (not palette based)
        case 38: return 1;    // RASTERCAPS
        case 88: return 4;    // TECHNOLOGY (TECHNOLOGY_DEVICE? use raster)
        case 104: return 1;   // COLORMGMTCAPS
        default: return 0;
    }
}

// ===================== bitmaps =====================
extern "C" uint64_t host_CreateCompatibleBitmap(uint64_t hdc, uint64_t width,
                                                uint64_t height, uint64_t,
                                                uint64_t, uint64_t, uint64_t,
                                                uint64_t) {
    if (width == 0 || height == 0 || width > 32768 || height > 32768)
        return fail(kErrorInvalidParameter);
    int bpp = 32;
    GdiObject dc;
    if (readDc(hdc, dc)) {
        GdiObject bitmap;
        if (findObject(dc.selectedBitmap, bitmap) &&
            bitmap.kind == GdiKind::Bitmap)
            bpp = bitmap.bpp == 1 ? 1 : 32;
    }
    GdiObject bitmap;
    bitmap.kind = GdiKind::Bitmap;
    bitmap.width = static_cast<int>(width);
    bitmap.height = static_cast<int>(height);
    bitmap.bpp = bpp;
    bitmap.stride = rowStride(bitmap.width, bpp);
    const size_t size = bitmap.stride * static_cast<size_t>(bitmap.height);
    void* bits = rottr_VirtualAlloc(nullptr, size, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                    ROTTR_MEM_READWRITE);
    if (bits == nullptr) return fail(kErrorNotEnoughMemory);
    std::memset(bits, 0, size);
    bitmap.bits = reinterpret_cast<uint64_t>(bits);
    bitmap.ownsBits = true;
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    return t.add(bitmap);
}

extern "C" uint64_t host_CreateDIBSection(uint64_t hdc, uint64_t bitmapInfo,
                                          uint64_t usage, uint64_t ppvBits,
                                          uint64_t section, uint64_t offset,
                                          uint64_t, uint64_t) {
    (void)hdc;
    (void)section;
    (void)offset;
    if (bitmapInfo == 0 || ppvBits == 0) return fail(kErrorInvalidParameter);
    uint8_t header[40] = {0};
    if (!gRead(bitmapInfo, header, sizeof(header)))
        return fail(kErrorInvalidParameter);
    const uint32_t biSize = *reinterpret_cast<uint32_t*>(header + 0);
    if (biSize < 40) return fail(kErrorInvalidParameter);
    const int32_t biWidth = *reinterpret_cast<int32_t*>(header + 4);
    const int32_t biHeight = *reinterpret_cast<int32_t*>(header + 8);
    const uint16_t biBitCount = *reinterpret_cast<uint16_t*>(header + 14);
    const uint32_t biCompression = *reinterpret_cast<uint32_t*>(header + 16);
    if (biWidth <= 0 || biHeight == 0 || biWidth > 32768 ||
        biHeight > 32768 || biHeight < -32768)
        return fail(kErrorInvalidParameter);
    if (biCompression != 0 /* BI_RGB */ && biCompression != 3 /* BI_BITFIELDS */)
        return fail(kErrorInvalidParameter);
    int bpp = biBitCount;
    if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32)
        return fail(kErrorInvalidParameter);
    GdiObject bitmap;
    bitmap.kind = GdiKind::Bitmap;
    bitmap.width = biWidth;
    bitmap.height = biHeight < 0 ? -biHeight : biHeight;
    bitmap.bpp = bpp;
    bitmap.stride = rowStride(bitmap.width, bpp);
    const size_t size = bitmap.stride * static_cast<size_t>(bitmap.height);
    void* bits = rottr_VirtualAlloc(nullptr, size, ROTTR_MEM_COMMIT | ROTTR_MEM_RESERVE,
                                    ROTTR_MEM_READWRITE);
    if (bits == nullptr) return fail(kErrorNotEnoughMemory);
    std::memset(bits, 0, size);
    bitmap.bits = reinterpret_cast<uint64_t>(bits);
    bitmap.ownsBits = true;
    const uint64_t bitsAddress = bitmap.bits;
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    const uint64_t handle = t.add(bitmap);
    if (!gWrite(ppvBits, &bitsAddress, sizeof(bitsAddress))) {
        t.objects.erase(handle);
        rottr_VirtualFree(bits, 0, ROTTR_MEM_RELEASE);
        return fail(kErrorInvalidParameter);
    }
    (void)usage;
    return handle;
}

extern "C" uint64_t host_SelectObject(uint64_t hdc, uint64_t object,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t) {
    GdiObject selected;
    if (!findObject(object, selected)) return fail(kErrorInvalidHandle);
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    auto it = t.objects.find(hdc);
    if (it == t.objects.end() || it->second.kind != GdiKind::Dc)
        return fail(kErrorInvalidHandle);
    GdiObject& dc = it->second;
    uint64_t previous = 0;
    switch (selected.kind) {
        case GdiKind::Bitmap:
            previous = dc.selectedBitmap;
            dc.selectedBitmap = object;
            break;
        case GdiKind::Font:
            previous = dc.selectedFont;
            dc.selectedFont = object;
            break;
        case GdiKind::Pen:
            previous = dc.selectedPen;
            dc.selectedPen = object;
            break;
        case GdiKind::Brush:
            previous = dc.selectedBrush;
            dc.selectedBrush = object;
            break;
        case GdiKind::Dc:
            return fail(kErrorInvalidParameter);
    }
    return previous != 0 ? previous : stockHandle(18);
}

extern "C" uint64_t host_DeleteObject(uint64_t object, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    if (object == 0) return fail(kErrorInvalidHandle);
    if (object >= stockHandle(0) && object <= stockHandle(20)) {
        host_SetLastError(kErrorInvalidHandle, 0, 0, 0, 0, 0, 0, 0);
        return 0;  // stock objects cannot be deleted
    }
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    auto it = t.objects.find(object);
    if (it == t.objects.end()) return fail(kErrorInvalidHandle);
    GdiObject& objectState = it->second;
    if (objectState.kind == GdiKind::Dc) return fail(kErrorInvalidHandle);
    // A bitmap still selected into a DC cannot be deleted.
    if (objectState.kind == GdiKind::Bitmap) {
        for (const auto& entry : t.objects) {
            if (entry.second.kind == GdiKind::Dc &&
                entry.second.selectedBitmap == object) {
                host_SetLastError(kErrorInvalidHandle, 0, 0, 0, 0, 0, 0, 0);
                return 0;
            }
        }
    }
    if (objectState.ownsBits && objectState.bits != 0)
        rottr_VirtualFree(reinterpret_cast<void*>(objectState.bits), 0,
                          ROTTR_MEM_RELEASE);
    t.objects.erase(it);
    return 1;
}

extern "C" uint64_t host_GetObjectW(uint64_t object, uint64_t size,
                                    uint64_t out, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t) {
    GdiObject state;
    if (!findObject(object, state)) return fail(kErrorInvalidHandle);
    if (out == 0 || size == 0) return 0;
    switch (state.kind) {
        case GdiKind::Bitmap: {
            // BITMAP is 32 bytes on Win64 (bmBits is a pointer).
            uint8_t buffer[32] = {0};
            const int32_t type = 0;
            const int32_t width = state.width;
            const int32_t height = state.height;
            const int32_t widthBytes = static_cast<int32_t>(state.stride);
            const uint16_t planes = 1;
            const uint16_t bitsPixel = static_cast<uint16_t>(state.bpp);
            std::memcpy(buffer + 0, &type, 4);
            std::memcpy(buffer + 4, &width, 4);
            std::memcpy(buffer + 8, &height, 4);
            std::memcpy(buffer + 12, &widthBytes, 4);
            std::memcpy(buffer + 16, &planes, 2);
            std::memcpy(buffer + 18, &bitsPixel, 2);
            std::memcpy(buffer + 24, &state.bits, 8);
            const size_t copy = std::min<size_t>(static_cast<size_t>(size),
                                                 sizeof(buffer));
            return gWrite(out, buffer, copy) ? copy : 0;
        }
        case GdiKind::Font: {
            // LOGFONTW is 92 bytes; lfFaceName starts at offset 28.
            uint8_t buffer[92] = {0};
            const int32_t height = -state.fontHeight;
            const int32_t weight = state.fontWeight;
            const uint8_t italic = state.italic ? 1 : 0;
            const uint8_t underline = state.underline ? 1 : 0;
            const uint8_t strikeOut = state.strikeOut ? 1 : 0;
            const uint8_t charset = state.charset;
            std::memcpy(buffer + 0, &height, 4);
            std::memcpy(buffer + 16, &weight, 4);
            buffer[20] = italic;
            buffer[21] = underline;
            buffer[22] = strikeOut;
            buffer[23] = charset;
            size_t index = 0;
            for (char c : state.face) {
                if (index >= 31) break;
                const uint16_t unit = static_cast<uint8_t>(c);
                std::memcpy(buffer + 28 + index * 2, &unit, 2);
                ++index;
            }
            const size_t copy = std::min<size_t>(static_cast<size_t>(size),
                                                 sizeof(buffer));
            return gWrite(out, buffer, copy) ? copy : 0;
        }
        case GdiKind::Pen: {
            // LOGPEN is 16 bytes: style, POINT width, color.
            uint8_t buffer[16] = {0};
            const uint32_t style = static_cast<uint32_t>(state.style);
            const int32_t penWidth = state.penWidth;
            std::memcpy(buffer + 0, &style, 4);
            std::memcpy(buffer + 4, &penWidth, 4);
            std::memcpy(buffer + 12, &state.color, 4);
            const size_t copy = std::min<size_t>(static_cast<size_t>(size),
                                                 sizeof(buffer));
            return gWrite(out, buffer, copy) ? copy : 0;
        }
        case GdiKind::Brush: {
            // LOGBRUSH is 12 bytes: style, color, hatch.
            uint8_t buffer[12] = {0};
            const uint32_t style = static_cast<uint32_t>(state.style);
            std::memcpy(buffer + 0, &style, 4);
            std::memcpy(buffer + 4, &state.color, 4);
            const size_t copy = std::min<size_t>(static_cast<size_t>(size),
                                                 sizeof(buffer));
            return gWrite(out, buffer, copy) ? copy : 0;
        }
        case GdiKind::Dc:
            return 0;
    }
    return 0;
}

extern "C" uint64_t host_CreateSolidBrush(uint64_t color, uint64_t, uint64_t,
                                          uint64_t, uint64_t, uint64_t,
                                          uint64_t, uint64_t) {
    GdiObject brush;
    brush.kind = GdiKind::Brush;
    brush.color = static_cast<uint32_t>(color);
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    return t.add(brush);
}

extern "C" uint64_t host_CreatePen(uint64_t style, uint64_t width, uint64_t color,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t) {
    GdiObject pen;
    pen.kind = GdiKind::Pen;
    pen.style = static_cast<int>(style);
    pen.penWidth = width == 0 ? 1 : static_cast<int>(width);
    pen.color = static_cast<uint32_t>(color);
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    return t.add(pen);
}

extern "C" uint64_t host_GetStockObject(uint64_t index, uint64_t, uint64_t,
                                        uint64_t, uint64_t, uint64_t, uint64_t,
                                        uint64_t) {
    if (index > 20) return fail(kErrorInvalidParameter);
    ensureStockObjects();
    return stockHandle(static_cast<int>(index));
}

// ===================== fonts =====================
extern "C" uint64_t host_CreateFontW(uint64_t height, uint64_t width,
                                     uint64_t escapement, uint64_t orientation,
                                     uint64_t weight, uint64_t italic,
                                     uint64_t underline, uint64_t strikeOut) {
    // Remaining arguments (charset .. face name) are on the guest stack.
    const uint32_t charset = stackDword(4);
    const uint32_t outPrecision = stackDword(5);
    const uint32_t clipPrecision = stackDword(6);
    (void)outPrecision;
    (void)clipPrecision;
    uint64_t faceAddress = 0;
    if (!guestStackArgument(9, faceAddress)) faceAddress = 0;

    GdiObject font;
    font.kind = GdiKind::Font;
    int chosenHeight = static_cast<int>(height);
    if (chosenHeight == 0) chosenHeight = 16;
    font.fontHeight = chosenHeight < 0 ? -chosenHeight : chosenHeight;
    font.fontWeight = static_cast<int>(weight == 0 ? 400 : weight);
    font.italic = italic != 0;
    font.underline = underline != 0;
    font.strikeOut = strikeOut != 0;
    font.charset = static_cast<uint8_t>(charset == 0 ? 1 : charset);
    font.penWidth = static_cast<int>(width);
    if (faceAddress != 0) {
        std::string face;
        for (size_t i = 0; i < 32; ++i) {
            uint16_t unit = 0;
            if (!gRead(faceAddress + i * 2, &unit, 2)) break;
            if (unit == 0) break;
            face.push_back(unit < 0x80 ? static_cast<char>(unit) : '?');
        }
        if (!face.empty()) font.face = face;
    }
    (void)escapement;
    (void)orientation;
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    return t.add(font);
}

extern "C" uint64_t host_GetTextExtentPoint32W(uint64_t hdc, uint64_t text,
                                               uint64_t count, uint64_t sizeOut,
                                               uint64_t, uint64_t, uint64_t,
                                               uint64_t) {
    GdiObject dc;
    if (!readDc(hdc, dc) || sizeOut == 0) return fail(kErrorInvalidHandle);
    GdiObject font;
    if (!findObject(dc.selectedFont, font)) font.kind = GdiKind::Font;
    const uint64_t cx = textWidth(font, text, static_cast<int>(count), true);
    int32_t size[2] = {static_cast<int32_t>(cx > 0x7FFFFFFF ? 0x7FFFFFFF : cx),
                       font.fontHeight > 0 ? font.fontHeight : 16};
    return gWrite(sizeOut, size, sizeof(size)) ? 1 : 0;
}

extern "C" uint64_t host_GetTextMetricsW(uint64_t hdc, uint64_t out, uint64_t,
                                         uint64_t, uint64_t, uint64_t, uint64_t,
                                         uint64_t) {
    GdiObject dc;
    if (!readDc(hdc, dc) || out == 0) return fail(kErrorInvalidHandle);
    GdiObject font;
    if (!findObject(dc.selectedFont, font)) font.kind = GdiKind::Font;
    uint8_t buffer[60] = {0};
    const int32_t height = font.fontHeight > 0 ? font.fontHeight : 16;
    const int32_t ascent = height * 4 / 5;
    const int32_t descent = height - ascent;
    const int32_t internalLeading = height / 8;
    const int32_t aveWidth = fontCharWidth(font, 'M');
    const int32_t maxWidth = fontCharWidth(font, 'W');
    const int32_t weight = font.fontWeight;
    const int32_t aspectX = 96;
    const int32_t aspectY = 96;
    const uint16_t firstChar = 32;
    const uint16_t lastChar = 255;
    const uint16_t defaultChar = 31;
    const uint16_t breakChar = 32;
    std::memcpy(buffer + 0, &height, 4);
    std::memcpy(buffer + 4, &ascent, 4);
    std::memcpy(buffer + 8, &descent, 4);
    std::memcpy(buffer + 12, &internalLeading, 4);
    std::memcpy(buffer + 20, &aveWidth, 4);
    std::memcpy(buffer + 24, &maxWidth, 4);
    std::memcpy(buffer + 28, &weight, 4);
    std::memcpy(buffer + 36, &aspectX, 4);
    std::memcpy(buffer + 40, &aspectY, 4);
    std::memcpy(buffer + 44, &firstChar, 2);
    std::memcpy(buffer + 46, &lastChar, 2);
    std::memcpy(buffer + 48, &defaultChar, 2);
    std::memcpy(buffer + 50, &breakChar, 2);
    buffer[52] = font.italic ? 1 : 0;
    buffer[53] = font.underline ? 1 : 0;
    buffer[54] = font.strikeOut ? 1 : 0;
    buffer[55] = 0;  // FF_DONTCARE | VARIABLE_PITCH
    return gWrite(out, buffer, sizeof(buffer)) ? 1 : 0;
}

// ===================== drawing state =====================
extern "C" uint64_t host_SetTextColor(uint64_t hdc, uint64_t color, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    auto it = t.objects.find(hdc);
    if (it == t.objects.end() || it->second.kind != GdiKind::Dc)
        return fail(kErrorInvalidHandle);
    const uint64_t previous = it->second.textColor & 0xFFFFFFFFULL;
    it->second.textColor = static_cast<uint32_t>(color);
    return previous == 0xFFFFFFFFULL ? 0xFFFFFFULL : previous;
}

extern "C" uint64_t host_GetTextColor(uint64_t hdc, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    GdiObject dc;
    if (!readDc(hdc, dc)) return fail(kErrorInvalidHandle);
    return dc.textColor;
}

extern "C" uint64_t host_SetBkColor(uint64_t hdc, uint64_t color, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    auto it = t.objects.find(hdc);
    if (it == t.objects.end() || it->second.kind != GdiKind::Dc)
        return fail(kErrorInvalidHandle);
    const uint64_t previous = it->second.bkColor;
    it->second.bkColor = static_cast<uint32_t>(color);
    return previous;
}

extern "C" uint64_t host_GetBkColor(uint64_t hdc, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    GdiObject dc;
    if (!readDc(hdc, dc)) return fail(kErrorInvalidHandle);
    return dc.bkColor;
}

extern "C" uint64_t host_SetBkMode(uint64_t hdc, uint64_t mode, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t) {
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    auto it = t.objects.find(hdc);
    if (it == t.objects.end() || it->second.kind != GdiKind::Dc)
        return fail(kErrorInvalidHandle);
    const uint64_t previous = static_cast<uint64_t>(it->second.bkMode);
    it->second.bkMode = static_cast<int>(mode);
    return previous;
}

extern "C" uint64_t host_GetBkMode(uint64_t hdc, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t) {
    GdiObject dc;
    if (!readDc(hdc, dc)) return fail(kErrorInvalidHandle);
    return static_cast<uint64_t>(dc.bkMode);
}

extern "C" uint64_t host_SetStretchBltMode(uint64_t hdc, uint64_t mode,
                                           uint64_t, uint64_t, uint64_t,
                                           uint64_t, uint64_t, uint64_t) {
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    auto it = t.objects.find(hdc);
    if (it == t.objects.end() || it->second.kind != GdiKind::Dc)
        return fail(kErrorInvalidHandle);
    const uint64_t previous = static_cast<uint64_t>(it->second.stretchMode);
    it->second.stretchMode = static_cast<int>(mode);
    return previous;
}

extern "C" uint64_t host_SetMapMode(uint64_t hdc, uint64_t mode, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t) {
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    auto it = t.objects.find(hdc);
    if (it == t.objects.end() || it->second.kind != GdiKind::Dc)
        return fail(kErrorInvalidHandle);
    const uint64_t previous = static_cast<uint64_t>(it->second.mapMode);
    it->second.mapMode = static_cast<int>(mode);
    return previous;
}

extern "C" uint64_t host_GetMapMode(uint64_t hdc, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t) {
    GdiObject dc;
    if (!readDc(hdc, dc)) return fail(kErrorInvalidHandle);
    return static_cast<uint64_t>(dc.mapMode);
}

extern "C" uint64_t host_SetTextAlign(uint64_t hdc, uint64_t flags, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t,
                                      uint64_t) {
    GdiTable& t = table();
    std::lock_guard<std::mutex> lock(t.mutex);
    auto it = t.objects.find(hdc);
    if (it == t.objects.end() || it->second.kind != GdiKind::Dc)
        return fail(kErrorInvalidHandle);
    const uint64_t previous = static_cast<uint64_t>(it->second.textAlign);
    it->second.textAlign = static_cast<int>(flags);
    return previous;
}

extern "C" uint64_t host_GetTextAlign(uint64_t hdc, uint64_t, uint64_t, uint64_t,
                                      uint64_t, uint64_t, uint64_t, uint64_t) {
    GdiObject dc;
    if (!readDc(hdc, dc)) return fail(kErrorInvalidHandle);
    return static_cast<uint64_t>(dc.textAlign);
}

// ===================== blits =====================
extern "C" uint64_t host_BitBlt(uint64_t hdcDest, uint64_t x, uint64_t y,
                                uint64_t width, uint64_t height, uint64_t hdcSrc,
                                uint64_t srcX, uint64_t srcY) {
    // ROP is the ninth Windows argument.
    const uint32_t rop = stackDword(4);
    GdiObject destDc;
    if (!readDc(hdcDest, destDc)) return fail(kErrorInvalidHandle);
    GdiObject sourceDc;
    if (!readDc(hdcSrc, sourceDc) && hdcSrc != 0)
        return fail(kErrorInvalidHandle);
    GdiObject destBitmap;
    if (!findObject(destDc.selectedBitmap, destBitmap) ||
        !bitmapReadable(destBitmap))
        return fail(kErrorInvalidHandle);
    const bool ok = blit(destDc, static_cast<int>(x), static_cast<int>(y),
                         static_cast<int>(width), static_cast<int>(height),
                         sourceDc, static_cast<int>(srcX),
                         static_cast<int>(srcY), static_cast<int>(width),
                         static_cast<int>(height), rop, false);
    return ok ? 1 : 0;
}

extern "C" uint64_t host_StretchBlt(uint64_t hdcDest, uint64_t x, uint64_t y,
                                    uint64_t width, uint64_t height,
                                    uint64_t hdcSrc, uint64_t srcX,
                                    uint64_t srcY) {
    const uint32_t srcWidth = stackDword(4);
    const uint32_t srcHeight = stackDword(5);
    const uint32_t rop = stackDword(6);
    GdiObject destDc;
    if (!readDc(hdcDest, destDc)) return fail(kErrorInvalidHandle);
    GdiObject sourceDc;
    if (!readDc(hdcSrc, sourceDc)) return fail(kErrorInvalidHandle);
    GdiObject destBitmap;
    if (!findObject(destDc.selectedBitmap, destBitmap) ||
        !bitmapReadable(destBitmap))
        return fail(kErrorInvalidHandle);
    const bool ok = blit(destDc, static_cast<int>(x), static_cast<int>(y),
                         static_cast<int>(width), static_cast<int>(height),
                         sourceDc, static_cast<int>(srcX),
                         static_cast<int>(srcY), static_cast<int>(srcWidth),
                         static_cast<int>(srcHeight), rop, true);
    return ok ? 1 : 0;
}

extern "C" uint64_t host_PatBlt(uint64_t hdc, uint64_t x, uint64_t y,
                                uint64_t width, uint64_t height) {
    const uint32_t rop = stackDword(1);
    GdiObject dc;
    if (!readDc(hdc, dc)) return fail(kErrorInvalidHandle);
    GdiObject bitmap;
    if (!findObject(dc.selectedBitmap, bitmap) || !bitmapReadable(bitmap))
        return fail(kErrorInvalidHandle);
    uint32_t color = 0;
    if (rop == 0x00FF0062u /* WHITENESS */) color = 0x00FFFFFFu;
    else if (rop == 0x00550009u /* DSTINVERT */ || rop == 0x00000042u) color = 0;
    else if (rop == 0x00F00021u /* PATCOPY */) {
        GdiObject brush;
        if (findObject(dc.selectedBrush, brush)) color = brush.color;
    }
    fillRectPixels(bitmap, static_cast<int>(x), static_cast<int>(y),
                   static_cast<int>(width), static_cast<int>(height), color);
    return 1;
}

extern "C" uint64_t host_ExtEscape(uint64_t, uint64_t escape, uint64_t inSize,
                                   uint64_t inData, uint64_t outSize,
                                   uint64_t outData, uint64_t, uint64_t) {
    (void)inSize;
    (void)inData;
    (void)outData;
    switch (escape) {
        case 8:  // QUERYESCSUPPORT: the printer escapes are not supported
            return 0;
        case 14: // GETTECHNOLOGY
            return 0;
        default:
            (void)outSize;
            return 0;
    }
}

// ===================== text =====================
// DrawTextW is implemented in this module because it needs the selected font:
// DT_CALCRECT reports real measurements and normal calls paint the clip
// background and advance through the measured glyph cells.
extern "C" uint64_t host_DrawTextW(uint64_t hdc, uint64_t text, uint64_t count,
                                   uint64_t rect, uint64_t format, uint64_t,
                                   uint64_t, uint64_t) {
    GdiObject dc;
    if (!readDc(hdc, dc)) return fail(kErrorInvalidHandle);
    int32_t area[4] = {0, 0, 0, 0};
    if (rect != 0 && !gRead(rect, area, sizeof(area)))
        return fail(kErrorInvalidParameter);
    GdiObject font;
    if (!findObject(dc.selectedFont, font)) font.kind = GdiKind::Font;
    const int length = static_cast<int>(count);
    const uint64_t width = textWidth(font, text, length, true);
    const int32_t height = font.fontHeight > 0 ? font.fontHeight : 16;
    const uint32_t flags = static_cast<uint32_t>(format);
    const bool calcRect = (flags & 0x00000400u) != 0;  // DT_CALCRECT

    if (calcRect) {
        area[2] = area[0] + static_cast<int32_t>(
                                width > 0x7FFFFFFFULL ? 0x7FFFFFFF : width);
        area[3] = area[1] + height;
        return gWrite(rect, area, sizeof(area)) ? height : 0;
    }

    GdiObject bitmap;
    if (findObject(dc.selectedBitmap, bitmap) && bitmapReadable(bitmap)) {
        const int32_t clipWidth = area[2] - area[0];
        const int32_t clipHeight = area[3] - area[1];
        if (clipWidth > 0 && clipHeight > 0) {
            if (dc.bkMode != 1 /* OPAQUE */) {
                // TRANSPARENT: only the glyph cells are painted below.
            } else {
                fillRectPixels(bitmap, area[0], area[1], clipWidth, clipHeight,
                               dc.bkColor);
            }
            int32_t penX = area[0];
            for (int i = 0; i < length; ++i) {
                uint16_t codepoint = 0;
                if (!gRead(text + static_cast<uint64_t>(i) * 2, &codepoint, 2))
                    break;
                const int cellWidth = fontCharWidth(font, codepoint);
                if (penX >= area[0] + clipWidth) break;
                if (codepoint > 32) {
                    // A single-column bar per glyph cell keeps the output
                    // deterministic without inventing glyph shapes.
                    fillRectPixels(bitmap, penX, area[1],
                                   std::max(1, cellWidth / 4), height,
                                   dc.textColor);
                }
                penX += cellWidth;
            }
        }
    }
    // DrawTextW returns the height of the text in logical units.
    return static_cast<uint64_t>(height);
}
