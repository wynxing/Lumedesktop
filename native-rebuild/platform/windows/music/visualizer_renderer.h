#pragma once

#include "core/music/melody_analysis.h"
#include "core/music/music_lyrics.h"
#include "core/music/music_preferences.h"
#include "core/music/music_types.h"
#include "core/music/visualizer_engine.h"
#include "platform/windows/music/glyph_atlas.h"

#include <windows.h>
#include <d3d11.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace lume::platform::windows {

struct VisualizerLyricInput {
    double startTime = 0.0;
    double endTime = 0.0;
    std::wstring text;
    std::wstring subtitle;
};

// Native D3D11 + precompiled HLSL + DirectWrite glyph atlas renderer for
// 3D curved lyrics and audio-reactive particle fields (StarRiver / Particles /
// Lumiere / Motif). Shares an external ID3D11Device so both swap-chain windows
// and headless WARP tests render identically.
class MusicVisualizerRenderer final {
public:
    static constexpr std::size_t kMaxParticleInstances = 256;
    static constexpr std::size_t kMaxGlyphInstances = 1024;

    MusicVisualizerRenderer() = default;
    ~MusicVisualizerRenderer() { Shutdown(); }
    MusicVisualizerRenderer(const MusicVisualizerRenderer&) = delete;
    MusicVisualizerRenderer& operator=(const MusicVisualizerRenderer&) = delete;

    bool Initialize(ID3D11Device*, ID3D11DeviceContext*, IDWriteFactory*);
    void Shutdown();
    bool Initialized() const noexcept { return device_ != nullptr; }

    // Swaps track lyrics and melody notes cleanly without reallocating GPU buffers.
    void SetTrack(std::string_view trackId, const std::vector<VisualizerLyricInput>& lines,
        const music::MelodyAnalysis& melody, std::string_view subtitleMode);

    bool Render(ID3D11RenderTargetView* rtv, const D3D11_RECT& scissorPx,
        float viewportWidthPx, float viewportHeightPx, float dpiScale,
        double playbackTimeSeconds, float dtSeconds, bool playing,
        const music::AudioAnalysis& analysis, const music::MusicPreferences& prefs,
        bool darkTheme, const float* stageBgPremulRgba);

    std::size_t GpuMemoryBytes() const noexcept;
    unsigned LastRenderedParticleCount() const noexcept { return lastParticleCount_; }
    unsigned LastRenderedGlyphCount() const noexcept { return lastGlyphCount_; }

private:
    struct alignas(16) FrameConstants {
        float viewProjection[16]{};
        float timeEnergyBeatBass[4]{};
        float midTrebleViewport[4]{};
        float tint[4]{};
        float worldTransform[4]{};
    };
    static_assert(sizeof(FrameConstants) == 128, "HLSL cbuffer VisualizerFrame size");

    struct GpuParticle {
        float positionSize[4]{};
        float color[4]{};
        float aux[4]{};
    };
    static_assert(sizeof(GpuParticle) == 48, "HLSL StructuredBuffer<Particle> stride");

    struct GpuGlyphInstance {
        float worldAnchorScale[4]{};
        float localOffsetSize[4]{};
        float uvRect[4]{};
        float color[4]{};
        float karaokeColorSpan[4]{};
        float lineSpan[4]{};
    };
    static_assert(sizeof(GpuGlyphInstance) == 96, "HLSL StructuredBuffer<GlyphInstance> stride");

    bool CreateShaders();
    bool CreatePipelineObjects();
    void DrawParticlePass(ID3D11VertexShader* vs, ID3D11PixelShader* ps,
        unsigned instanceCount, ID3D11BlendState* blend);

    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    IDWriteFactory* dwrite_ = nullptr;

    DirectWriteGlyphAtlas atlas_;
    music::VisualizerEngine engine_;
    music::Lyrics3DLayout lyricsLayout_;

    std::string trackId_;
    std::string subtitleMode_ = "translation";
    std::vector<VisualizerLyricInput> lines_;
    std::vector<music::LyricLine> timingLines_;
    double melodyTempo_ = 0.0;
    std::size_t melodyBeatCount_ = 0;

    std::vector<GpuParticle> particleScratch_;
    std::vector<GpuGlyphInstance> glyphScratch_;
    unsigned lastParticleCount_ = 0;
    unsigned lastGlyphCount_ = 0;
    double elapsedTime_ = 0.0;

    Microsoft::WRL::ComPtr<ID3D11Buffer> constantBuffer_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> particleBuffer_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> particleSrv_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> glyphBuffer_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> glyphSrv_;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> particlesVs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> particlesPs_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> starRiverVs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> starRiverPs_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> lumiereVs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> lumierePs_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> motifVs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> motifPs_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> lyricsVs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> lyricsPs_;

    Microsoft::WRL::ComPtr<ID3D11BlendState> alphaBlend_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> additiveBlend_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depthDisabled_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> linearSampler_;
};

}  // namespace lume::platform::windows
