#include "platform/windows/music/glyph_atlas.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lume::platform::windows {
namespace {

constexpr std::size_t kMaxCachedLines = 192;

std::uint64_t MakeGlyphKey(std::uint32_t faceId, std::uint16_t glyphIndex, float emSize) noexcept {
    const auto quantized = static_cast<std::uint32_t>(std::clamp<long>(std::lround(emSize * 2.f), 1L, 4095L));
    return (static_cast<std::uint64_t>(faceId) << 32) |
           (static_cast<std::uint64_t>(quantized) << 16) |
           static_cast<std::uint64_t>(glyphIndex);
}

std::wstring MakeLineKey(std::wstring_view text, std::wstring_view fontFamily, float fontSizePx) {
    std::wstring key;
    const auto sizeInt = static_cast<int>(std::clamp<long>(std::lround(fontSizePx), 8L, 160L));
    key.reserve(text.size() + fontFamily.size() + 16);
    key.append(std::to_wstring(sizeInt));
    key.push_back(L'|');
    key.append(fontFamily);
    key.push_back(L'|');
    key.append(text);
    return key;
}

class GlyphRunCollector final : public IDWriteTextRenderer {
public:
    struct RunGlyph {
        IDWriteFontFace* face = nullptr;
        float emSize = 0.f;
        std::uint16_t glyphIndex = 0;
        float x = 0.f;
        float y = 0.f;
        bool sideways = false;
        std::uint32_t bidiLevel = 0;
    };

    std::vector<RunGlyph> collected;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        if (riid == __uuidof(IDWriteTextRenderer) ||
            riid == __uuidof(IDWritePixelSnapping) ||
            riid == __uuidof(IUnknown)) {
            *ppvObject = static_cast<IDWriteTextRenderer*>(this);
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* isDisabled) override {
        if (!isDisabled) return E_INVALIDARG;
        *isDisabled = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) override {
        if (!transform) return E_INVALIDARG;
        *transform = DWRITE_MATRIX{1.f, 0.f, 0.f, 1.f, 0.f, 0.f};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* pixelsPerDip) override {
        if (!pixelsPerDip) return E_INVALIDARG;
        *pixelsPerDip = 1.f;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT baselineOriginX, FLOAT baselineOriginY,
        DWRITE_MEASURING_MODE, const DWRITE_GLYPH_RUN* glyphRun,
        const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
        if (!glyphRun || !glyphRun->fontFace || !glyphRun->glyphIndices) return S_OK;
        float advanceX = 0.f;
        for (UINT32 i = 0; i < glyphRun->glyphCount; ++i) {
            const float adv = glyphRun->glyphAdvances ? glyphRun->glyphAdvances[i] : 0.f;
            const float ox = glyphRun->glyphOffsets ? glyphRun->glyphOffsets[i].advanceOffset : 0.f;
            const float oy = glyphRun->glyphOffsets ? glyphRun->glyphOffsets[i].ascenderOffset : 0.f;
            RunGlyph g;
            g.face = glyphRun->fontFace;
            g.emSize = glyphRun->fontEmSize;
            g.glyphIndex = glyphRun->glyphIndices[i];
            g.x = baselineOriginX + advanceX + ox;
            g.y = baselineOriginY - oy;
            g.sideways = glyphRun->isSideways != FALSE;
            g.bidiLevel = glyphRun->bidiLevel;
            collected.push_back(g);
            advanceX += adv;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override {
        return S_OK;
    }
};

}  // namespace

bool DirectWriteGlyphAtlas::Initialize(ID3D11Device* device, ID3D11DeviceContext* context, IDWriteFactory* dwrite) {
    Shutdown();
    if (!device || !context || !dwrite) return false;
    device_ = device;
    context_ = context;
    dwrite_ = dwrite;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kAtlasSize;
    desc.Height = kAtlasSize;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, atlasTex_.GetAddressOf()))) {
        Shutdown();
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_R8_UNORM;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    if (FAILED(device_->CreateShaderResourceView(atlasTex_.Get(), &srvDesc, atlasSrv_.GetAddressOf()))) {
        Shutdown();
        return false;
    }

    ResetAtlasContent();
    return true;
}

void DirectWriteGlyphAtlas::Shutdown() {
    lineCache_.clear();
    lineLru_.clear();
    glyphCache_.clear();
    fontFaces_.clear();
    atlasSrv_.Reset();
    atlasTex_.Reset();
    device_ = nullptr;
    context_ = nullptr;
    dwrite_ = nullptr;
    cursorX_ = 1;
    cursorY_ = 1;
    rowHeight_ = 0;
}

void DirectWriteGlyphAtlas::ResetAtlasContent() {
    cursorX_ = 1;
    cursorY_ = 1;
    rowHeight_ = 0;
    ++epoch_;
    glyphCache_.clear();
    fontFaces_.clear();
    lineCache_.clear();
    lineLru_.clear();
}

void DirectWriteGlyphAtlas::BeginFrame() {
    if (!atlasTex_) return;
    if (Occupancy() > 0.78f) ResetAtlasContent();
}

std::uint32_t DirectWriteGlyphAtlas::RegisterFontFace(IDWriteFontFace* face) {
    for (std::size_t i = 0; i < fontFaces_.size(); ++i) {
        if (fontFaces_[i].Get() == face) return static_cast<std::uint32_t>(i);
    }
    fontFaces_.push_back(face);
    return static_cast<std::uint32_t>(fontFaces_.size() - 1);
}

const DirectWriteGlyphAtlas::AtlasGlyph* DirectWriteGlyphAtlas::RasterizeGlyph(
    std::uint32_t faceId, IDWriteFontFace* face, std::uint16_t glyphIndex,
    float emSize, bool sideways, std::uint32_t bidiLevel) {
    const std::uint64_t key = MakeGlyphKey(faceId, glyphIndex, emSize);
    if (const auto it = glyphCache_.find(key); it != glyphCache_.end()) return &it->second;

    const float zeroAdvance = 0.f;
    const DWRITE_GLYPH_OFFSET zeroOffset{0.f, 0.f};
    DWRITE_GLYPH_RUN run{};
    run.fontFace = face;
    run.fontEmSize = emSize;
    run.glyphCount = 1;
    run.glyphIndices = &glyphIndex;
    run.glyphAdvances = &zeroAdvance;
    run.glyphOffsets = &zeroOffset;
    run.isSideways = sideways ? TRUE : FALSE;
    run.bidiLevel = bidiLevel;

    Microsoft::WRL::ComPtr<IDWriteGlyphRunAnalysis> analysis;
    if (FAILED(dwrite_->CreateGlyphRunAnalysis(&run, 1.f, nullptr,
            DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL,
            0.f, 0.f, analysis.GetAddressOf())) || !analysis) {
        return nullptr;
    }

    RECT bounds{};
    if (FAILED(analysis->GetAlphaTextureBounds(DWRITE_TEXTURE_CLEARTYPE_3x1, &bounds))) return nullptr;
    const int w = bounds.right - bounds.left;
    const int h = bounds.bottom - bounds.top;
    if (w <= 0 || h <= 0 || w > static_cast<int>(kAtlasSize - 2) || h > static_cast<int>(kAtlasSize - 2)) {
        const auto inserted = glyphCache_.emplace(key, AtlasGlyph{});
        return &inserted.first->second;
    }

    const std::size_t pixelCount = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    rgbScratch_.resize(pixelCount * 3);
    if (FAILED(analysis->CreateAlphaTexture(DWRITE_TEXTURE_CLEARTYPE_3x1, &bounds,
            rgbScratch_.data(), static_cast<UINT32>(rgbScratch_.size())))) {
        return nullptr;
    }

    alphaScratch_.resize(pixelCount);
    for (std::size_t i = 0; i < pixelCount; ++i) {
        const unsigned sum = static_cast<unsigned>(rgbScratch_[i * 3]) +
                             static_cast<unsigned>(rgbScratch_[i * 3 + 1]) +
                             static_cast<unsigned>(rgbScratch_[i * 3 + 2]);
        alphaScratch_[i] = static_cast<std::uint8_t>((sum + 1u) / 3u);
    }

    const unsigned uw = static_cast<unsigned>(w);
    const unsigned uh = static_cast<unsigned>(h);
    if (cursorX_ + uw + 1u > kAtlasSize) {
        cursorX_ = 1u;
        cursorY_ += rowHeight_ + 1u;
        rowHeight_ = 0u;
    }
    if (cursorY_ + uh + 1u > kAtlasSize) return nullptr;

    D3D11_BOX box{};
    box.left = cursorX_;
    box.top = cursorY_;
    box.front = 0;
    box.right = cursorX_ + uw;
    box.bottom = cursorY_ + uh;
    box.back = 1;
    context_->UpdateSubresource(atlasTex_.Get(), 0, &box, alphaScratch_.data(), uw, 0);

    AtlasGlyph entry;
    entry.hasBitmap = true;
    entry.offsetLeft = static_cast<float>(bounds.left);
    entry.offsetTop = static_cast<float>(bounds.top);
    entry.widthPx = static_cast<float>(w);
    entry.heightPx = static_cast<float>(h);
    const float inv = 1.f / static_cast<float>(kAtlasSize);
    entry.u0 = static_cast<float>(cursorX_) * inv;
    entry.v0 = static_cast<float>(cursorY_) * inv;
    entry.u1 = static_cast<float>(cursorX_ + uw) * inv;
    entry.v1 = static_cast<float>(cursorY_ + uh) * inv;

    cursorX_ += uw + 1u;
    rowHeight_ = std::max(rowHeight_, uh);

    const auto inserted = glyphCache_.emplace(key, entry);
    return &inserted.first->second;
}

const ShapedLyricLine* DirectWriteGlyphAtlas::ShapeLine(std::wstring_view text,
    std::wstring_view fontFamily, float fontSizePx) {
    if (!atlasTex_ || !dwrite_ || text.empty()) return nullptr;
    const std::wstring_view family = fontFamily.empty() ? L"Segoe UI Variable Text" : fontFamily;
    const std::wstring key = MakeLineKey(text, family, fontSizePx);
    if (const auto it = lineCache_.find(key); it != lineCache_.end()) {
        lineLru_.splice(lineLru_.begin(), lineLru_, it->second.lruIt);
        return &it->second.line;
    }

    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt;
    const std::wstring familyStr(family);
    HRESULT hr = dwrite_->CreateTextFormat(familyStr.c_str(), nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, fontSizePx, L"", fmt.GetAddressOf());
    if (FAILED(hr) || !fmt) {
        if (FAILED(dwrite_->CreateTextFormat(L"Segoe UI Variable Text", nullptr,
                DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                fontSizePx, L"", fmt.GetAddressOf())) || !fmt) {
            return nullptr;
        }
    }
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
            fmt.Get(), 4096.f, 256.f, layout.GetAddressOf())) || !layout) {
        return nullptr;
    }

    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) return nullptr;

    GlyphRunCollector collector;
    if (FAILED(layout->Draw(nullptr, &collector, 0.f, 0.f))) return nullptr;

    ShapedLyricLine shaped;
    shaped.widthPx = std::max(1.f, metrics.widthIncludingTrailingWhitespace);
    shaped.heightPx = std::max(1.f, metrics.height);
    const float originX = metrics.width * 0.5f;
    const float originY = metrics.height * 0.5f;
    const float invWidth = 1.f / std::max(1.f, metrics.width);

    for (const auto& run : collector.collected) {
        if (!run.face) continue;
        const std::uint32_t faceId = RegisterFontFace(run.face);
        const AtlasGlyph* glyph = RasterizeGlyph(faceId, run.face, run.glyphIndex,
            run.emSize, run.sideways, run.bidiLevel);
        if (!glyph || !glyph->hasBitmap) continue;

        const float left = run.x + glyph->offsetLeft;
        const float top = run.y + glyph->offsetTop;
        const float right = left + glyph->widthPx;

        ShapedGlyphQuad quad;
        quad.halfW = glyph->widthPx * 0.5f;
        quad.halfH = glyph->heightPx * 0.5f;
        quad.centerX = (left + quad.halfW) - originX;
        quad.centerY = originY - (top + quad.halfH);
        quad.u0 = glyph->u0;
        quad.v0 = glyph->v0;
        quad.u1 = glyph->u1;
        quad.v1 = glyph->v1;
        quad.lineT0 = std::clamp(left * invWidth, 0.f, 1.f);
        quad.lineT1 = std::clamp(right * invWidth, 0.f, 1.f);
        shaped.glyphs.push_back(quad);
    }

    while (lineCache_.size() >= kMaxCachedLines && !lineLru_.empty()) {
        lineCache_.erase(lineLru_.back());
        lineLru_.pop_back();
    }
    lineLru_.push_front(key);
    const auto inserted = lineCache_.emplace(key, LineCacheEntry{std::move(shaped), lineLru_.begin()});
    return &inserted.first->second.line;
}

}  // namespace lume::platform::windows
