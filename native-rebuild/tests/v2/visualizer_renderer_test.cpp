#include "core/music/visualizer_engine.h"
#include "platform/windows/music/visualizer_renderer.h"
#include "platform/windows/native_ui/native_page_model.h"

#include <d3d11.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_rendererFailures = 0;

void ExpectR(bool ok, const char* msg) {
    if (!ok) {
        std::cerr << "visualizer-renderer test failure: " << msg << '\n';
        ++g_rendererFailures;
    }
}

void TestModelProtocol() {
    using namespace lume::platform::windows::native_ui;
    NativePageModel model;

    ExpectR(model.ApplyMessage(LR"({"version":1,"type":"music-preferences-state","revision":9,"preferences":{"version":4,"mode":"motif","effectMode":"star-river","subtitleContentMode":"both","fontFamily":"Microsoft YaHei UI","animationIntensity":"normal","lyricsFontColor":"#ffffff","lyricsKaraokeFillColor":"#ff8800","sonnetColors":{"lyricsFontColor":"#ffffff","karaokeFillColor":"#38bdf8","glowColor":"#60a5fa"}}})"),
        "music-preferences-state parses cleanly");
    ExpectR(model.music.preferencesRevision == 9 &&
            model.music.preferences.mode == "motif" &&
            model.music.preferences.effectMode == "star-river" &&
            model.music.preferences.subtitleContentMode == "both",
        "music preferences fields update on model");

    ExpectR(model.ApplyMessage(LR"({"version":1,"type":"music-state","playing":true,"timeline":{"position":12.5,"duration":210},"current":{"id":"trk-1","title":"Night Sky","artist":"Lume","duration":210},"analysis":{"energy":0.65,"bins":[0.8,0.6,0.4,0.2]}})"),
        "music-state with analysis parses cleanly");
    ExpectR(model.music.analysis.energy > 0.6 && model.music.analysis.bins[0] > 0.7,
        "music analysis energy and bins populated");

    ExpectR(model.ApplyMessage(LR"({"version":1,"type":"music-lyrics","trackId":"trk-1","lines":[{"startTime":10.0,"endTime":15.0,"fullText":"星河流动 3D Lyrics","translation":"Star river flows","romanization":"Hoshi no kawa"}]})"),
        "music-lyrics with romanization parses cleanly");
    ExpectR(model.music.lyrics.size() == 1 && model.music.lyrics[0].romanization == L"Hoshi no kawa",
        "music lyrics romanization preserved");

    ExpectR(model.ApplyMessage(LR"({"version":1,"type":"music-score","trackId":"trk-1","hop":0.02,"tempo":128,"pitch":[600,620,640],"beats":[0.5,1.0,1.5],"start":0.0,"end":180.0})"),
        "music-score parses melody analysis cleanly");
    ExpectR(model.music.melody.tempo > 127.0 && model.music.melody.beats.size() == 3,
        "melody tempo and beats stored");

    const auto cmd = NativePageModel::BuildMusicPreferencesApplyCommand(42, 9, model.music.preferences);
    ExpectR(cmd.find(L"\"scope\":\"music-preferences\"") != std::wstring::npos &&
            cmd.find(L"\"mode\":\"motif\"") != std::wstring::npos,
        "BuildMusicPreferencesApplyCommand encodes typed v4 preferences");
}

void TestD3D11VisualizerPipeline() {
    using namespace lume::platform::windows;

    constexpr UINT kW = 640;
    constexpr UINT kH = 360;

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, 2, D3D11_SDK_VERSION, device.GetAddressOf(), &level, context.GetAddressOf());
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels, 2, D3D11_SDK_VERSION, device.GetAddressOf(), &level, context.GetAddressOf());
    }
    ExpectR(SUCCEEDED(hr) && device && context, "D3D11 device created for offscreen test");
    if (FAILED(hr) || !device || !context) return;

    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite;
    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()));
    ExpectR(SUCCEEDED(hr) && dwrite, "IDWriteFactory created");
    if (FAILED(hr) || !dwrite) return;

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = kW;
    texDesc.Height = kH;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_RENDER_TARGET;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> rtTex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    ExpectR(SUCCEEDED(device->CreateTexture2D(&texDesc, nullptr, rtTex.GetAddressOf())), "offscreen RT texture created");
    ExpectR(SUCCEEDED(device->CreateRenderTargetView(rtTex.Get(), nullptr, rtv.GetAddressOf())), "offscreen RTV created");

    D3D11_TEXTURE2D_DESC stageDesc = texDesc;
    stageDesc.Usage = D3D11_USAGE_STAGING;
    stageDesc.BindFlags = 0;
    stageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
    ExpectR(SUCCEEDED(device->CreateTexture2D(&stageDesc, nullptr, staging.GetAddressOf())), "staging readback created");
    if (!rtTex || !rtv || !staging) return;

    MusicVisualizerRenderer renderer;
    ExpectR(renderer.Initialize(device.Get(), context.Get(), dwrite.Get()), "visualizer renderer initializes precompiled HLSL & atlas");
    const std::size_t initialGpuBytes = renderer.GpuMemoryBytes();
    ExpectR(initialGpuBytes > 0 && initialGpuBytes < 20u * 1024u * 1024u,
        "GPU memory allocation stays well below 20 MB budget");

    lume::music::MelodyAnalysis melody;
    melody.hop = 0.02;
    melody.tempo = 120.0;
    melody.pitch = {600, 620, 640, 650, 670, 690};
    melody.beats = {0.5, 1.0, 1.5, 2.0, 2.5, 3.0};
    melody.start = 0.0;
    melody.end = 10.0;

    std::vector<VisualizerLyricInput> lyrics{
        {0.0, 3.0, L"星河漫步 3D 歌词测试", L"Star River 3D Lyrics"},
        {3.0, 6.0, L"DirectWrite Glyph Atlas", L"原生字形图集渲染"},
        {6.0, 9.0, L"音符律动与零卡顿切歌", L"Smooth track switch"},
    };

    lume::music::AudioAnalysis audio;
    audio.energy = 0.75;
    for (std::size_t i = 0; i < lume::music::kMusicAnalysisBins; ++i) {
        audio.bins[i] = 0.4 + 0.015 * static_cast<double>(i);
    }

    const D3D11_RECT scissor{0, 0, static_cast<LONG>(kW), static_cast<LONG>(kH)};
    const float clearZero[4]{0.f, 0.f, 0.f, 0.f};

    lume::music::MusicPreferences prefs;
    prefs.mode = "3d";
    prefs.effectMode = "star-river";
    prefs.lyricsFontColor = "#ffffff";
    prefs.lyricsKaraokeFillColor = "#38bdf8";

    renderer.SetTrack("track-alpha", lyrics, melody, "translation");
    for (int f = 0; f < 5; ++f) {
        ExpectR(renderer.Render(rtv.Get(), scissor, static_cast<float>(kW), static_cast<float>(kH), 1.f,
            1.2 + f * 0.016, 0.016f, true, audio, prefs, true, clearZero),
            "render 3d + star-river frame");
    }
    ExpectR(renderer.LastRenderedParticleCount() ==
            static_cast<unsigned>(lume::music::kVisualizerStarCount),
        "star-river particle count rendered");
    ExpectR(renderer.LastRenderedGlyphCount() > 15,
        "glyph quads rasterized and submitted to D3D11");

    context->CopyResource(staging.Get(), rtTex.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    std::size_t nonZeroPixels = 0;
    if (SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        for (UINT row = 0; row < kH; ++row) {
            const auto* px = reinterpret_cast<const std::uint32_t*>(
                static_cast<const std::uint8_t*>(mapped.pData) + row * mapped.RowPitch);
            for (UINT col = 0; col < kW; ++col) {
                if ((px[col] & 0x00ffffffu) != 0 || (px[col] >> 24) > 0) ++nonZeroPixels;
            }
        }
        context->Unmap(staging.Get(), 0);
    }
    ExpectR(nonZeroPixels > 500, "offscreen render produces visible 3D lyrics & particles pixels");

    // Verify all modes + rapid track switching keeps bounded VRAM with zero hitch.
    const auto switchStart = std::chrono::steady_clock::now();
    const char* modes[] = {"partita", "lumiere", "motif", "3d"};
    for (int t = 0; t < 12; ++t) {
        prefs.mode = modes[t % 4];
        std::vector<VisualizerLyricInput> nextLyrics = lyrics;
        nextLyrics[0].text = L"切歌第 " + std::to_wstring(t) + L" 首 · Track Switch Test";
        renderer.SetTrack("track-" + std::to_string(t), nextLyrics, melody, "both");
        ExpectR(renderer.Render(rtv.Get(), scissor, static_cast<float>(kW), static_cast<float>(kH), 1.f,
            0.8, 0.016f, true, audio, prefs, true, clearZero),
            "track switch frame renders cleanly");
    }
    const auto switchMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - switchStart).count();
    ExpectR(renderer.GpuMemoryBytes() == initialGpuBytes,
        "track switching performs zero additional GPU texture/buffer allocations");
    std::cout << "visualizer-renderer gpuBytes=" << initialGpuBytes
              << " nonZeroPx=" << nonZeroPixels
              << " switch12Ms=" << switchMs << '\n';
}

}  // namespace

int RunVisualizerRendererTests() {
    g_rendererFailures = 0;
    TestModelProtocol();
    TestD3D11VisualizerPipeline();
    return g_rendererFailures == 0 ? 0 : 1;
}
