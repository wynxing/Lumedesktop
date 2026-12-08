#include "platform/windows/music/visualizer_renderer.h"

#include "visualizer_shader_bytecode.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lume::platform::windows {
namespace {

constexpr float kCameraDistance = 12.f;
constexpr float kCameraFovYRad = 44.f * 3.14159265f / 180.f;
constexpr float kNearPlane = 0.1f;
constexpr float kFarPlane = 64.f;
constexpr float kWorldUnitsPerPixel = 0.0115f;

void BuildRowMajorViewProj(float aspect, float camX, float camY, float camZ, float* out16) noexcept {
    const float yScale = 1.f / std::tan(kCameraFovYRad * 0.5f);
    const float xScale = yScale / std::max(aspect, 0.25f);
    const float a = kFarPlane / (kNearPlane - kFarPlane);
    const float b = (kNearPlane * kFarPlane) / (kNearPlane - kFarPlane);
    std::memset(out16, 0, sizeof(float) * 16);
    out16[0] = xScale;
    out16[5] = yScale;
    out16[10] = a;
    out16[11] = -1.f;
    out16[12] = -camX * xScale;
    out16[13] = -camY * yScale;
    out16[14] = -camZ * a + b;
    out16[15] = camZ;
}

int ActiveLyricIndexAt(const std::vector<music::LyricLine>& lines, double timeSeconds) noexcept {
    if (lines.empty()) return -1;
    std::size_t low = 0;
    std::size_t high = lines.size();
    while (low < high) {
        const std::size_t mid = low + (high - low) / 2;
        if (lines[mid].startTime <= timeSeconds) low = mid + 1;
        else high = mid;
    }
    return low == 0 ? 0 : static_cast<int>(low - 1);
}

std::wstring Utf8ToWideLocal(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

}  // namespace

bool MusicVisualizerRenderer::Initialize(ID3D11Device* device, ID3D11DeviceContext* context,
    IDWriteFactory* dwrite) {
    Shutdown();
    if (!device || !context || !dwrite) return false;
    device_ = device;
    context_ = context;
    dwrite_ = dwrite;

    if (!atlas_.Initialize(device_, context_, dwrite_) ||
        !CreateShaders() ||
        !CreatePipelineObjects()) {
        Shutdown();
        return false;
    }
    return true;
}

void MusicVisualizerRenderer::Shutdown() {
    atlas_.Shutdown();
    linearSampler_.Reset();
    depthDisabled_.Reset();
    rasterizer_.Reset();
    additiveBlend_.Reset();
    alphaBlend_.Reset();
    lyricsPs_.Reset();
    lyricsVs_.Reset();
    motifPs_.Reset();
    motifVs_.Reset();
    lumierePs_.Reset();
    lumiereVs_.Reset();
    starRiverPs_.Reset();
    starRiverVs_.Reset();
    particlesPs_.Reset();
    particlesVs_.Reset();
    glyphSrv_.Reset();
    glyphBuffer_.Reset();
    particleSrv_.Reset();
    particleBuffer_.Reset();
    constantBuffer_.Reset();
    particleScratch_.clear();
    glyphScratch_.clear();
    device_ = nullptr;
    context_ = nullptr;
    dwrite_ = nullptr;
    lastParticleCount_ = 0;
    lastGlyphCount_ = 0;
}

bool MusicVisualizerRenderer::CreateShaders() {
    namespace bc = visualizer_bytecode;
    const auto mkVs = [this](const void* code, std::size_t size, ID3D11VertexShader** out) {
        return SUCCEEDED(device_->CreateVertexShader(code, size, nullptr, out));
    };
    const auto mkPs = [this](const void* code, std::size_t size, ID3D11PixelShader** out) {
        return SUCCEEDED(device_->CreatePixelShader(code, size, nullptr, out));
    };
    return mkVs(bc::kParticlesVs, sizeof(bc::kParticlesVs), particlesVs_.GetAddressOf()) &&
           mkPs(bc::kParticlesPs, sizeof(bc::kParticlesPs), particlesPs_.GetAddressOf()) &&
           mkVs(bc::kStarRiverVs, sizeof(bc::kStarRiverVs), starRiverVs_.GetAddressOf()) &&
           mkPs(bc::kStarRiverPs, sizeof(bc::kStarRiverPs), starRiverPs_.GetAddressOf()) &&
           mkVs(bc::kLumiereVs, sizeof(bc::kLumiereVs), lumiereVs_.GetAddressOf()) &&
           mkPs(bc::kLumierePs, sizeof(bc::kLumierePs), lumierePs_.GetAddressOf()) &&
           mkVs(bc::kMotifVs, sizeof(bc::kMotifVs), motifVs_.GetAddressOf()) &&
           mkPs(bc::kMotifPs, sizeof(bc::kMotifPs), motifPs_.GetAddressOf()) &&
           mkVs(bc::kLyricsVs, sizeof(bc::kLyricsVs), lyricsVs_.GetAddressOf()) &&
           mkPs(bc::kLyricsPs, sizeof(bc::kLyricsPs), lyricsPs_.GetAddressOf());
}

bool MusicVisualizerRenderer::CreatePipelineObjects() {
    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(FrameConstants);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&cbDesc, nullptr, constantBuffer_.GetAddressOf()))) return false;

    const auto createStructured = [this](std::size_t stride, std::size_t count,
        ID3D11Buffer** buf, ID3D11ShaderResourceView** srv) {
        D3D11_BUFFER_DESC bDesc{};
        bDesc.ByteWidth = static_cast<UINT>(stride * count);
        bDesc.Usage = D3D11_USAGE_DYNAMIC;
        bDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        bDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bDesc.StructureByteStride = static_cast<UINT>(stride);
        if (FAILED(device_->CreateBuffer(&bDesc, nullptr, buf))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC sDesc{};
        sDesc.Format = DXGI_FORMAT_UNKNOWN;
        sDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sDesc.Buffer.FirstElement = 0;
        sDesc.Buffer.NumElements = static_cast<UINT>(count);
        return SUCCEEDED(device_->CreateShaderResourceView(*buf, &sDesc, srv));
    };

    if (!createStructured(sizeof(GpuParticle), kMaxParticleInstances,
            particleBuffer_.GetAddressOf(), particleSrv_.GetAddressOf()) ||
        !createStructured(sizeof(GpuGlyphInstance), kMaxGlyphInstances,
            glyphBuffer_.GetAddressOf(), glyphSrv_.GetAddressOf())) {
        return false;
    }

    D3D11_BLEND_DESC alphaDesc{};
    alphaDesc.RenderTarget[0].BlendEnable = TRUE;
    alphaDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    alphaDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    alphaDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    alphaDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    alphaDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    alphaDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    alphaDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&alphaDesc, alphaBlend_.GetAddressOf()))) return false;

    D3D11_BLEND_DESC addDesc = alphaDesc;
    addDesc.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    addDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    addDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    if (FAILED(device_->CreateBlendState(&addDesc, additiveBlend_.GetAddressOf()))) return false;

    D3D11_RASTERIZER_DESC rastDesc{};
    rastDesc.FillMode = D3D11_FILL_SOLID;
    rastDesc.CullMode = D3D11_CULL_NONE;
    rastDesc.ScissorEnable = TRUE;
    rastDesc.DepthClipEnable = FALSE;
    if (FAILED(device_->CreateRasterizerState(&rastDesc, rasterizer_.GetAddressOf()))) return false;

    D3D11_DEPTH_STENCIL_DESC dsDesc{};
    dsDesc.DepthEnable = FALSE;
    dsDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (FAILED(device_->CreateDepthStencilState(&dsDesc, depthDisabled_.GetAddressOf()))) return false;

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    return SUCCEEDED(device_->CreateSamplerState(&sampDesc, linearSampler_.GetAddressOf()));
}

void MusicVisualizerRenderer::SetTrack(std::string_view trackId,
    const std::vector<VisualizerLyricInput>& lines, const music::MelodyAnalysis& melody,
    std::string_view subtitleMode) {
    const bool showSubtitle = (subtitleMode != "none");
    bool linesChanged = (trackId != trackId_ || lines.size() != lines_.size() || subtitleMode != subtitleMode_);
    if (!linesChanged) {
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (lines[i].text != lines_[i].text || lines[i].subtitle != lines_[i].subtitle ||
                lines[i].startTime != lines_[i].startTime) {
                linesChanged = true;
                break;
            }
        }
    }
    if (linesChanged) {
        trackId_ = std::string(trackId);
        subtitleMode_ = std::string(subtitleMode);
        lines_ = lines;
        timingLines_.clear();
        timingLines_.reserve(lines_.size());
        for (const auto& item : lines_) {
            music::LyricLine ll;
            ll.startTime = item.startTime;
            ll.endTime = item.endTime;
            ll.fullText = item.text.empty() ? "" : "L";
            if (showSubtitle && !item.subtitle.empty()) ll.translation = "S";
            timingLines_.push_back(std::move(ll));
        }
        lyricsLayout_.SetLines(timingLines_, showSubtitle);
    }

    if (melody.beats.size() != melodyBeatCount_ || melody.tempo != melodyTempo_ || linesChanged) {
        melodyTempo_ = melody.tempo;
        melodyBeatCount_ = melody.beats.size();
        engine_.SetMotifNotes(music::BuildMotifNotes(melody));
    }
}

void MusicVisualizerRenderer::DrawParticlePass(ID3D11VertexShader* vs, ID3D11PixelShader* ps,
    unsigned instanceCount, ID3D11BlendState* blend) {
    if (!vs || !ps || instanceCount == 0) return;
    const float blendFactor[4]{};
    context_->OMSetBlendState(blend, blendFactor, 0xffffffffu);
    context_->VSSetShader(vs, nullptr, 0);
    context_->PSSetShader(ps, nullptr, 0);
    context_->DrawInstanced(6, instanceCount, 0, 0);
}

bool MusicVisualizerRenderer::Render(ID3D11RenderTargetView* rtv, const D3D11_RECT& scissorPx,
    float viewportWidthPx, float viewportHeightPx, float dpiScale,
    double playbackTimeSeconds, float dtSeconds, bool playing,
    const music::AudioAnalysis& analysis, const music::MusicPreferences& prefs,
    bool darkTheme, const float* stageBgPremulRgba) {
    if (!device_ || !context_ || !rtv) return false;
    const float safeDt = std::clamp(std::isfinite(dtSeconds) ? dtSeconds : 0.f, 0.f, 0.08f);
    if (playing) elapsedTime_ += safeDt;

    float intensityScale = 1.f;
    if (prefs.animationIntensity == "calm") intensityScale = 0.55f;
    else if (prefs.animationIntensity == "chaotic") intensityScale = 1.45f;

    const music::VisualizerMode sceneMode = music::ResolveVisualizerMode(prefs.mode, prefs.effectMode);
    engine_.SetMode(sceneMode);
    engine_.Update(analysis, playbackTimeSeconds, safeDt * intensityScale);

    const int activeLine = ActiveLyricIndexAt(timingLines_, playbackTimeSeconds);
    lyricsLayout_.Update(playbackTimeSeconds, activeLine, safeDt);

    const auto& instances = engine_.Instances();
    const unsigned particleCount = static_cast<unsigned>(std::min(instances.size(), kMaxParticleInstances));
    particleScratch_.resize(particleCount);
    for (unsigned i = 0; i < particleCount; ++i) {
        const auto& src = instances[i];
        GpuParticle& dst = particleScratch_[i];
        dst.positionSize[0] = src.x;
        dst.positionSize[1] = src.y;
        dst.positionSize[2] = src.z;
        dst.positionSize[3] = src.size;
        dst.color[0] = src.r;
        dst.color[1] = src.g;
        dst.color[2] = src.b;
        dst.color[3] = src.a;
        dst.aux[0] = src.seed;
        dst.aux[1] = 0.f;
        dst.aux[2] = 0.f;
        dst.aux[3] = 0.f;
    }

    if (particleCount > 0) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context_->Map(particleBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, particleScratch_.data(), particleCount * sizeof(GpuParticle));
            context_->Unmap(particleBuffer_.Get(), 0);
        }
    }

    atlas_.BeginFrame();
    const std::wstring fontFamily = Utf8ToWideLocal(prefs.fontFamily);
    const bool isSonnet = (prefs.mode == "sonnet");
    const auto baseColor = music::ParseHexRgb(
        isSonnet ? prefs.sonnetLyricsFontColor : prefs.lyricsFontColor,
        darkTheme ? music::RgbColor{0.96f, 0.96f, 0.98f} : music::RgbColor{0.12f, 0.13f, 0.18f});
    const auto karaokeColor = music::ParseHexRgb(
        isSonnet ? prefs.sonnetKaraokeFillColor : prefs.lyricsKaraokeFillColor,
        music::RgbColor{0.58f, 0.44f, 0.98f});
    const float fontPxPrimary = std::clamp(38.f * dpiScale, 20.f, 72.f);
    const float fontPxSub = std::clamp(24.f * dpiScale, 14.f, 44.f);
    const float pixelToWorld = kWorldUnitsPerPixel / std::max(dpiScale, 0.5f);

    glyphScratch_.clear();
    for (const auto& placement : lyricsLayout_.Placements()) {
        if (placement.opacity <= 0.01f || placement.lineIndex < 0 ||
            static_cast<std::size_t>(placement.lineIndex) >= lines_.size()) {
            continue;
        }
        const auto& lineData = lines_[static_cast<std::size_t>(placement.lineIndex)];
        const std::wstring& text = placement.translation ? lineData.subtitle : lineData.text;
        if (text.empty()) continue;

        const float pxSize = placement.translation ? fontPxSub : fontPxPrimary;
        const auto* shaped = atlas_.ShapeLine(text, fontFamily, pxSize);
        if (!shaped) continue;

        for (const auto& glyph : shaped->glyphs) {
            if (glyphScratch_.size() >= kMaxGlyphInstances) break;
            GpuGlyphInstance inst{};
            inst.worldAnchorScale[0] = placement.x;
            inst.worldAnchorScale[1] = placement.y;
            inst.worldAnchorScale[2] = placement.z;
            inst.worldAnchorScale[3] = placement.scale;
            inst.localOffsetSize[0] = glyph.centerX * pixelToWorld;
            inst.localOffsetSize[1] = glyph.centerY * pixelToWorld;
            inst.localOffsetSize[2] = glyph.halfW * pixelToWorld;
            inst.localOffsetSize[3] = glyph.halfH * pixelToWorld;
            inst.uvRect[0] = glyph.u0;
            inst.uvRect[1] = glyph.v0;
            inst.uvRect[2] = glyph.u1;
            inst.uvRect[3] = glyph.v1;
            inst.color[0] = baseColor.r;
            inst.color[1] = baseColor.g;
            inst.color[2] = baseColor.b;
            inst.color[3] = placement.opacity;
            inst.karaokeColorSpan[0] = karaokeColor.r;
            inst.karaokeColorSpan[1] = karaokeColor.g;
            inst.karaokeColorSpan[2] = karaokeColor.b;
            inst.karaokeColorSpan[3] = placement.glow;
            inst.lineSpan[0] = glyph.lineT0;
            inst.lineSpan[1] = glyph.lineT1;
            inst.lineSpan[2] = placement.karaoke;
            inst.lineSpan[3] = (placement.lineIndex == activeLine) ? 1.f : 0.f;
            glyphScratch_.push_back(inst);
        }
        if (glyphScratch_.size() >= kMaxGlyphInstances) break;
    }

    const unsigned glyphCount = static_cast<unsigned>(glyphScratch_.size());
    if (glyphCount > 0) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context_->Map(glyphBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, glyphScratch_.data(), glyphCount * sizeof(GpuGlyphInstance));
            context_->Unmap(glyphBuffer_.Get(), 0);
        }
    }

    float focusX = 0.f;
    float focusY = 0.f;
    float focusZ = 0.f;
    float worldScale = 1.f;
    if (sceneMode == music::VisualizerMode::Motif && !instances.empty()) {
        const auto& head = instances.back();
        focusX = head.x;
        focusY = head.y * 0.35f;
        focusZ = head.z * 0.45f;
    }

    const float vpW = std::max(1.f, viewportWidthPx);
    const float vpH = std::max(1.f, viewportHeightPx);
    FrameConstants cb{};
    BuildRowMajorViewProj(vpW / vpH, 0.f, 0.f, kCameraDistance, cb.viewProjection);
    const auto& spec = engine_.Spectrum();
    cb.timeEnergyBeatBass[0] = static_cast<float>(elapsedTime_ + playbackTimeSeconds * 0.25);
    cb.timeEnergyBeatBass[1] = spec.energy;
    cb.timeEnergyBeatBass[2] = spec.beat;
    cb.timeEnergyBeatBass[3] = spec.bass;
    cb.midTrebleViewport[0] = spec.mid;
    cb.midTrebleViewport[1] = spec.treble;
    cb.midTrebleViewport[2] = vpW;
    cb.midTrebleViewport[3] = vpH;
    cb.tint[0] = darkTheme ? 1.f : 0.72f;
    cb.tint[1] = darkTheme ? 1.f : 0.76f;
    cb.tint[2] = darkTheme ? 1.f : 0.92f;
    cb.tint[3] = darkTheme ? 0.92f : 0.78f;
    cb.worldTransform[0] = focusX;
    cb.worldTransform[1] = focusY;
    cb.worldTransform[2] = focusZ;
    cb.worldTransform[3] = worldScale;

    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context_->Map(constantBuffer_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, &cb, sizeof(cb));
            context_->Unmap(constantBuffer_.Get(), 0);
        }
    }

    const D3D11_VIEWPORT vp{
        static_cast<float>(scissorPx.left),
        static_cast<float>(scissorPx.top),
        vpW,
        vpH,
        0.f,
        1.f,
    };

    context_->ClearState();
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    if (stageBgPremulRgba) context_->ClearRenderTargetView(rtv, stageBgPremulRgba);
    context_->RSSetViewports(1, &vp);
    context_->RSSetScissorRects(1, &scissorPx);
    context_->RSSetState(rasterizer_.Get());
    context_->OMSetDepthStencilState(depthDisabled_.Get(), 0);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ID3D11Buffer* cbs[1]{constantBuffer_.Get()};
    context_->VSSetConstantBuffers(0, 1, cbs);
    context_->PSSetConstantBuffers(0, 1, cbs);

    ID3D11ShaderResourceView* srvs[3]{
        particleSrv_.Get(),
        glyphSrv_.Get(),
        atlas_.ShaderResourceView(),
    };
    context_->VSSetShaderResources(0, 3, srvs);
    context_->PSSetShaderResources(0, 3, srvs);

    ID3D11SamplerState* samplers[1]{linearSampler_.Get()};
    context_->PSSetSamplers(0, 1, samplers);

    if (prefs.effectMode == "star-river" || sceneMode == music::VisualizerMode::StarRiver) {
        DrawParticlePass(starRiverVs_.Get(), starRiverPs_.Get(),
            static_cast<unsigned>(music::kVisualizerStarCount), additiveBlend_.Get());
    }
    if (sceneMode == music::VisualizerMode::Particles) {
        DrawParticlePass(particlesVs_.Get(), particlesPs_.Get(), particleCount, additiveBlend_.Get());
    } else if (sceneMode == music::VisualizerMode::Lumiere) {
        DrawParticlePass(lumiereVs_.Get(), lumierePs_.Get(), particleCount, additiveBlend_.Get());
    } else if (sceneMode == music::VisualizerMode::Motif) {
        DrawParticlePass(motifVs_.Get(), motifPs_.Get(), particleCount, alphaBlend_.Get());
    }

    if (glyphCount > 0) {
        DrawParticlePass(lyricsVs_.Get(), lyricsPs_.Get(), glyphCount, alphaBlend_.Get());
    }

    ID3D11ShaderResourceView* nullSrvs[3]{};
    context_->VSSetShaderResources(0, 3, nullSrvs);
    context_->PSSetShaderResources(0, 3, nullSrvs);
    context_->OMSetRenderTargets(0, nullptr, nullptr);

    lastParticleCount_ = particleCount;
    lastGlyphCount_ = glyphCount;
    return true;
}

std::size_t MusicVisualizerRenderer::GpuMemoryBytes() const noexcept {
    if (!device_) return 0;
    return atlas_.GpuMemoryBytes() +
           sizeof(FrameConstants) +
           kMaxParticleInstances * sizeof(GpuParticle) +
           kMaxGlyphInstances * sizeof(GpuGlyphInstance);
}

}  // namespace lume::platform::windows
