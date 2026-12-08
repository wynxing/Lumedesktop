#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace lume::platform::windows {

struct ShapedGlyphQuad {
    float centerX = 0.f;  // local line space in pixels (line centered around X=0)
    float centerY = 0.f;  // +Y is up
    float halfW = 0.f;
    float halfH = 0.f;
    float u0 = 0.f;
    float v0 = 0.f;
    float u1 = 0.f;
    float v1 = 0.f;
    float lineT0 = 0.f;   // normalized [0..1] horizontal span across line
    float lineT1 = 0.f;
};

struct ShapedLyricLine {
    float widthPx = 0.f;
    float heightPx = 0.f;
    std::vector<ShapedGlyphQuad> glyphs;
};

// Bounded single-texture R8_UNORM DirectWrite glyph atlas (1024x1024 = 1 MB VRAM).
// Lazily shapes only requested lines via IDWriteTextLayout so track switches stay
// sub-millisecond and allocate no new GPU textures.
class DirectWriteGlyphAtlas final {
public:
    static constexpr unsigned kAtlasSize = 1024;

    bool Initialize(ID3D11Device*, ID3D11DeviceContext*, IDWriteFactory*);
    void Shutdown();

    // Call once before shaping a frame's visible lines. Resets shelf packing only
    // between frames if occupancy exceeded 75%, preventing mid-frame UV invalidation.
    void BeginFrame();

    const ShapedLyricLine* ShapeLine(std::wstring_view text, std::wstring_view fontFamily,
        float fontSizePx);

    ID3D11ShaderResourceView* ShaderResourceView() const noexcept { return atlasSrv_.Get(); }
    std::size_t GpuMemoryBytes() const noexcept {
        return atlasTex_ ? static_cast<std::size_t>(kAtlasSize) * kAtlasSize : 0;
    }
    unsigned AtlasEpoch() const noexcept { return epoch_; }
    float Occupancy() const noexcept {
        return static_cast<float>(cursorY_ + rowHeight_) / static_cast<float>(kAtlasSize);
    }

private:
    struct AtlasGlyph {
        bool hasBitmap = false;
        float offsetLeft = 0.f;
        float offsetTop = 0.f;
        float widthPx = 0.f;
        float heightPx = 0.f;
        float u0 = 0.f;
        float v0 = 0.f;
        float u1 = 0.f;
        float v1 = 0.f;
    };

    struct LineCacheEntry {
        ShapedLyricLine line;
        std::list<std::wstring>::iterator lruIt;
    };

    void ResetAtlasContent();
    std::uint32_t RegisterFontFace(IDWriteFontFace* face);
    const AtlasGlyph* RasterizeGlyph(std::uint32_t faceId, IDWriteFontFace* face,
        std::uint16_t glyphIndex, float emSize, bool sideways, std::uint32_t bidiLevel);

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    IDWriteFactory* dwrite_ = nullptr;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> atlasTex_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> atlasSrv_;

    unsigned cursorX_ = 1;
    unsigned cursorY_ = 1;
    unsigned rowHeight_ = 0;
    unsigned epoch_ = 0;

    std::vector<Microsoft::WRL::ComPtr<IDWriteFontFace>> fontFaces_;
    std::unordered_map<std::uint64_t, AtlasGlyph> glyphCache_;
    std::list<std::wstring> lineLru_;
    std::unordered_map<std::wstring, LineCacheEntry> lineCache_;
    std::vector<std::uint8_t> rgbScratch_;
    std::vector<std::uint8_t> alphaScratch_;
};

}  // namespace lume::platform::windows
