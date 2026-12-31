#pragma once

#ifdef _WIN32
#include "ps2/font_raster.hpp"
#include <filesystem>
#include <string>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace ps2::font::gdi {
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kMaxFont = 16u << 20;
struct FileStamp {
    BY_HANDLE_FILE_INFORMATION id{};
    FILE_BASIC_INFO basic{};
    bool operator==(const FileStamp &o) const {
        return id.dwVolumeSerialNumber == o.id.dwVolumeSerialNumber &&
            id.nFileIndexHigh == o.id.nFileIndexHigh && id.nFileIndexLow == o.id.nFileIndexLow &&
            id.nFileSizeHigh == o.id.nFileSizeHigh && id.nFileSizeLow == o.id.nFileSizeLow &&
            basic.CreationTime.QuadPart == o.basic.CreationTime.QuadPart &&
            basic.LastWriteTime.QuadPart == o.basic.LastWriteTime.QuadPart &&
            basic.ChangeTime.QuadPart == o.basic.ChangeTime.QuadPart &&
            basic.FileAttributes == o.basic.FileAttributes;
    }
};
struct SourceFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
    FileStamp stamp{};
    ~SourceFile() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    SourceFile() = default;
    SourceFile(const SourceFile &) = delete;
    SourceFile &operator=(const SourceFile &) = delete;
    bool snapshot(FileStamp &s) const {
        return GetFileInformationByHandle(handle, &s.id) &&
            GetFileInformationByHandleEx(handle, FileBasicInfo, &s.basic, sizeof s.basic);
    }
    bool open(const std::filesystem::path &path, std::string &error) {
        // Deny writes and deletion while the selected font is in use.
        if (handle != INVALID_HANDLE_VALUE) throw std::logic_error("TTF already open");
        handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE || !snapshot(stamp) ||
            (stamp.id.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            stamp.id.nFileSizeHigh || stamp.id.nFileSizeLow > kMaxFont ||
            path.extension() != L".ttf") {
            error = "private bundled TTF required";
            return false;
        }
        return true;
    }
    bool read(Bytes &bytes, std::string &error) const {
        bytes.resize(stamp.id.nFileSizeLow);
        DWORD n = 0;
        if (!ReadFile(handle, bytes.data(), DWORD(bytes.size()), &n, nullptr) || n != bytes.size()) {
            error = "private TTF read failed";
            return false;
        }
        FileStamp after;
        if (!snapshot(after) || !(stamp == after)) {
            error = "private TTF changed during read";
            return false;
        }
        return true;
    }
};
inline std::wstring wide(const std::string &s) {
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    std::wstring result(n, L'\0');
    if (n) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), result.data(), n);
    return result;
}

// Optional typographic corrections are chosen by the caller for each glyph.
struct Placement {
    int baseline;
    int inset;
    bool proportional;
    bool blank;
    bool fit_width;
    char32_t align_bottom_to; // zero keeps the original vertical bearing
};

// Own one private registration and its GDI objects on the calling thread.
// Keep the source handle pinned until after this object is destroyed.
class PrivateFont {
    Bytes supplied, bitmap;
    HANDLE memory{};
    HDC dc{};
    HFONT font{};
    HGDIOBJ old{};
    bool ready{};
public:
    PrivateFont() = default;
    PrivateFont(const PrivateFont &) = delete;
    PrivateFont &operator=(const PrivateFont &) = delete;
    ~PrivateFont() {
        // Deselect/delete every GDI consumer BEFORE unregistering the font or
        // releasing its bytes/pinned file. Also runs for partial initialization.
        if (dc && old && old != HGDI_ERROR) SelectObject(dc, old);
        if (font) DeleteObject(font);
        if (dc) DeleteDC(dc);
        if (memory) RemoveFontMemResourceEx(memory);
    }
    bool initialize(const SourceFile &source, const std::wstring &face_name,
                    int weight, int em, std::string &error) {
        if (memory) throw std::logic_error("TTF already registered");
        if (em <= 0 || face_name.empty() || face_name.size() >= LF_FACESIZE ||
            face_name.find(L'\0') != std::wstring::npos) {
            error = "invalid exact font metrics"; return false;
        }
        if (!source.read(supplied, error)) return false;
        DWORD count = 0;
        memory = AddFontMemResourceEx(supplied.data(), DWORD(supplied.size()), nullptr, &count);
        if (!memory || !count) { error = "AddFontMemResourceEx private registration failed"; return false; }
        dc = CreateCompatibleDC(nullptr);
        if (!dc) { error = "CreateCompatibleDC failed"; return false; }
        font = CreateFontW(-em, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face_name.c_str());
        if (!font) { error = "CreateFontW exact face failed"; return false; }
        old = SelectObject(dc, font);
        if (!old || old == HGDI_ERROR) { error = "SelectObject failed"; return false; }
        wchar_t face[64]{};
        if (!GetTextFaceW(dc, 64, face) || lstrcmpW(face, face_name.c_str()) != 0) {
            error = "exact font face substitution refused"; return false;
        }
        TEXTMETRICW tm{};
        if (!GetTextMetricsW(dc, &tm)) { error = "GetTextMetricsW failed"; return false; }
        auto be16 = [&](std::size_t p) -> unsigned {
            if (p > supplied.size() || supplied.size() - p < 2) throw std::runtime_error("TTF field bound");
            return unsigned(supplied[p]) * 256 + supplied[p + 1];
        };
        auto be32 = [&](std::size_t p) -> std::uint32_t { return (std::uint32_t(be16(p)) << 16) | be16(p + 2); };
        bool actual_weight = false;
        const auto tables = be16(4);
        for (unsigned i = 0; i < tables; ++i) {
            const std::size_t p = 12 + std::size_t(i) * 16;
            if (be32(p) != 0x4f532f32) continue;
            const auto at = be32(p + 8), size = be32(p + 12);
            if (at > supplied.size() || size > supplied.size() - at || size < 6)
                throw std::runtime_error("OS/2 table bound");
            actual_weight = int(be16(at + 4)) == weight;
        }
        if (!actual_weight) { error = "exact intrinsic TTF weight mismatch (synthetic weight refused)"; return false; }
        const auto n = GetFontData(dc, 0, 0, nullptr, 0);
        if (n == GDI_ERROR || n != supplied.size()) { error = "selected font is not the bundled TTF"; return false; }
        Bytes actual(n);
        if (GetFontData(dc, 0, 0, actual.data(), n) != n || actual != supplied) {
            error = "selected private font data drift/substitution"; return false;
        }
        FileStamp after;
        if (!source.snapshot(after) || !(source.stamp == after)) {
            error = "private TTF changed during registration"; return false;
        }
        if (tm.tmWeight != weight || tm.tmHeight - tm.tmInternalLeading != em) {
            error = "exact font weight/em mismatch"; return false;
        }
        ready = true;
        return true;
    }

    template<int side, class Metrics>
    bool glyph(char32_t c, const Placement &p, Tile<side> &out, std::string &error, Metrics *metrics) {
        const auto bmp = [](char32_t v) { return v <= 0xffff && !(v >= 0xd800 && v <= 0xdfff); };
        if (!ready || !bmp(c) || !bmp(p.align_bottom_to)) {
            error = "prepared private face and BMP scalar required"; return false;
        }
        const wchar_t ch = wchar_t(c);
        WORD index = 0xffff;
        if (GetGlyphIndicesW(dc, &ch, 1, &index, GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR || index == 0xffff || !index) {
            error = "missing actual private font glyph"; return false;
        }
        MAT2 matrix{{0,1},{0,0},{0,0},{0,1}};
        GLYPHMETRICS gm{};
        if (p.blank) {
            if (GetGlyphOutlineW(dc, index, GGO_METRICS | GGO_GLYPH_INDEX, &gm, 0, nullptr, &matrix) == GDI_ERROR || gm.gmCellIncX <= 0 || gm.gmCellIncX > side) {
                error = "blank advance bound"; return false;
            }
            out.fill(0);
            if (metrics) *metrics = {int(gm.gmCellIncX), 0};
            return true;
        }
        constexpr UINT flags = GGO_GRAY8_BITMAP | GGO_GLYPH_INDEX;
        auto outline_size = [&] { return GetGlyphOutlineW(dc, index, flags, &gm, 0, nullptr, &matrix); };
        auto bytes = outline_size();
        if (p.fit_width && bytes != GDI_ERROR) {
            const int bearing = p.proportional ? int(gm.gmptGlyphOrigin.x) + p.inset : 0;
            const int width = std::max(int(gm.gmCellIncX), int(gm.gmBlackBoxX) + bearing);
            if (width > side) {
                // Leave one pixel for GDI's integral metrics rounding.
                matrix.eM11 = {WORD((side - 1) * 65536u / unsigned(width)), 0};
                bytes = outline_size();
            }
        }
        if (bytes == GDI_ERROR || !bytes || bytes > 65536) { error = "unavailable glyph outline"; return false; }
        const int x = p.proportional ? int(gm.gmptGlyphOrigin.x) + p.inset : (side - int(gm.gmBlackBoxX)) / 2;
        int y = p.baseline - gm.gmptGlyphOrigin.y;
        if (p.align_bottom_to) {
            const wchar_t reference = wchar_t(p.align_bottom_to);
            WORD dot = 0xffff;
            GLYPHMETRICS dm{};
            if (GetGlyphIndicesW(dc, &reference, 1, &dot, GGI_MARK_NONEXISTING_GLYPHS) == GDI_ERROR ||
                dot == 0xffff || !dot || GetGlyphOutlineW(dc, dot, GGO_METRICS | GGO_GLYPH_INDEX,
                    &dm, 0, nullptr, &matrix) == GDI_ERROR || !dm.gmBlackBoxY) {
                error = "reference glyph baseline unavailable"; return false;
            }
            y = p.baseline - int(dm.gmptGlyphOrigin.y) + int(dm.gmBlackBoxY) - int(gm.gmBlackBoxY);
        }
        if (gm.gmCellIncX <= 0 || gm.gmCellIncX > side) { error = "glyph advance bound"; return false; }
        if (metrics) *metrics = {int(gm.gmCellIncX), int(gm.gmptGlyphOrigin.x) + int(gm.gmBlackBoxX) + (p.proportional ? p.inset : 0)};
        if (x < 0 || y < 0 || x + gm.gmBlackBoxX > side || y + gm.gmBlackBoxY > side) {
            error = "glyph would crop outside " + std::to_string(side) + "x" + std::to_string(side) + ": " + std::to_string(x) + "," + std::to_string(y) + " + " +
                std::to_string(gm.gmBlackBoxX) + "," + std::to_string(gm.gmBlackBoxY); return false;
        }
        bitmap.resize(bytes);
        if (GetGlyphOutlineW(dc, index, flags, &gm, bytes, bitmap.data(), &matrix) == GDI_ERROR) {
            error = "glyph outline read failed"; return false;
        }
        const unsigned stride = (gm.gmBlackBoxX + 3) & ~3u;
        if (std::uint64_t(stride) * gm.gmBlackBoxY > bytes) { error = "glyph bitmap stride bound"; return false; }
        if (!pack_alpha4<side>({bitmap, unsigned(gm.gmBlackBoxX), unsigned(gm.gmBlackBoxY), stride, 64}, x, y, out)) {
            error = "GDI gray level bound"; return false;
        }
        if (std::all_of(out.begin(), out.end(), [](auto b) { return b == 0; })) { error = "empty actual glyph"; return false; }
        return true;
    }
};
} // namespace ps2::font::gdi
#endif
