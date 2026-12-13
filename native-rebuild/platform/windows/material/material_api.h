#pragma once
#include <windows.h>
#include <stdint.h>
#include <stddef.h>
inline constexpr UINT LumeMaterialStatusChangedMessage=WM_APP+0x5a0;

// Versioned C ABI: no CRT objects, allocation ownership, or C++ types cross DLLs.
// Calls on a handle must be serialized by its window's UI thread.
struct LumeMaterialPanel { float x,y,width,height,radius; };
// One sampled state of a V7 timeline; fields as in LumeMaterialParameters (DIP).
struct LumeMaterialKeyframe {
    float lensX,lensY,lensWidth,lensHeight;
    float contentX,contentY,contentWidth,contentHeight;
    float opacity,cornerRadius;
    uint32_t panelCount;
    LumeMaterialPanel panels[8];
    // Opacity of the content layer on its own (net, not on top of `opacity`),
    // so content can fade in after the glass and out before it.
    float contentOpacity;
};
struct LumeMaterialParameters {
    uint32_t size;
    HWND owner;
    // 0 or 3: liquid glass (materials/liquid-glass-studio.h, tuned by LumeStudioSettings),
    // 1: frosted widget, 2: original frosted panel overlay,
    // 4: the retired classic liquid shader; no setting offers it.
    // opticalProfile 5: island outline with attached top shoulders.
    // The other profiles select frosted variants; liquid glass ignores them.
    uint32_t frosted,opticalProfile,lightForeground;
    uint32_t pressed,reducedMotion;
    float contactX,contactY;
    uint32_t panelCount;
    LumeMaterialPanel panels[8];
    float cornerRadius; // DIP; zero retains the original material radius.
    HWND sceneAnchor; // Optional source-stack anchor; null samples below owner.
    uint32_t bottomInset; // DIP below the glass body; foreground HWND is unchanged.
    // Double alignment keeps this extension after the complete V4 ABI, including padding.
    double innerRadius; // DIP; zero preserves rectangular widgets, positive renders an annulus.
    uint32_t opacityEnabled; // Opt in; zero retains the fully opaque material used by existing widgets.
    float opacity; // 0..1, following the owner's foreground animation progress.
    // V7 (optional): an explicit lens rectangle (DIP from the owner's client
    // origin; it may extend past the window) instead of the client area, and a
    // premultiplied BGRA content layer composed over the glass in the same
    // frame (DIP from the lens origin). An owner animating both glass and
    // content hands them to one presenter so they cannot reach the screen on
    // different frames. Pixels are copied during the call when the generation
    // changes; the pointer need not outlive it.
    // lensOverride 2 (with a timeline): the timeline is relative to the owner's
    // client origin at the call that hands it over, and stays put while the owner
    // window moves or resizes during the motion.
    uint32_t lensOverride;
    float lensX,lensY,lensWidth,lensHeight;
    uint32_t contentEnabled;
    float contentX,contentY,contentWidth,contentHeight;
    const uint32_t* contentPixels;
    uint32_t contentPixelWidth,contentPixelHeight,contentGeneration;
    // V7 timeline (optional, with lensOverride and contentEnabled): the owner's
    // whole motion sampled every timelineStepMs from timelineStart (a
    // QueryPerformanceCounter value). The glass evaluates it for the moment
    // each frame reaches the screen, so the motion follows its curve exactly
    // however late the owner's thread runs. Frames are copied during the call
    // when timelineStart changes; the last frame holds after the end.
    const LumeMaterialKeyframe* timeline;
    uint32_t timelineCount;
    float timelineStepMs;
    int64_t timelineStart;
    // V8: profile-5 island outline, 0 floating capsule .. 1 attached.
    // Optional array of timelineCount values, following the V7 timeline clock.
    float islandShape;
    const float* islandShapeTimeline;
    // V9: which set of LumeStudioSettings a liquid glass uses (see
    // LumeMaterialSetStudioSettingsFn). The caller chooses the numbers.
    uint32_t studioScope;
    // V10: optional backdrop routing hint (0=auto shared Kawase/scene,
    // 1=prefer shared 1/4-res Dual Kawase desktop backdrop,
    // 2=popup native DWM Acrylic/BackdropBrush without WGC capture).
    uint32_t backdropPreference;
};
inline constexpr uint32_t LumeMaterialBackdropAuto=0;
inline constexpr uint32_t LumeMaterialBackdropSharedKawase=1;
inline constexpr uint32_t LumeMaterialBackdropPopupDwm=2;
inline constexpr uint32_t LumeMaterialParametersV9Size=offsetof(LumeMaterialParameters,backdropPreference);
inline constexpr uint32_t LumeMaterialParametersV8Size=offsetof(LumeMaterialParameters,studioScope);
inline constexpr uint32_t LumeMaterialParametersV7Size=offsetof(LumeMaterialParameters,islandShape);
inline constexpr uint32_t LumeMaterialParametersV1Size=offsetof(LumeMaterialParameters,cornerRadius);
inline constexpr uint32_t LumeMaterialParametersV2Size=offsetof(LumeMaterialParameters,sceneAnchor);
inline constexpr uint32_t LumeMaterialParametersV3Size=offsetof(LumeMaterialParameters,bottomInset);
inline constexpr uint32_t LumeMaterialParametersV4Size=offsetof(LumeMaterialParameters,innerRadius);
inline constexpr uint32_t LumeMaterialParametersV5Size=offsetof(LumeMaterialParameters,opacityEnabled);
inline constexpr uint32_t LumeMaterialParametersV6Size=offsetof(LumeMaterialParameters,lensOverride);
struct LumeMaterialStatus {
    uint32_t size,initialized,frameReady,failed,frames;
    int32_t lastError;
    uint32_t sources,readySources,scenePixels,surfacePixels;
};
struct LumeMaterialStatisticsData {
    uint32_t size,users,devices,captures;
    uint32_t renderThreads,sharedBackdropPixels,perScenePixels,dwmAcrylicUsers;
};
inline constexpr uint32_t LumeMaterialStatisticsV1Size=offsetof(LumeMaterialStatisticsData,renderThreads);
using LumeMaterialHandle=uint64_t;
using LumeMaterialAttachFn=LumeMaterialHandle (__cdecl*)(const LumeMaterialParameters*);
using LumeMaterialUpdateFn=int (__cdecl*)(LumeMaterialHandle,const LumeMaterialParameters*);
using LumeMaterialDetachFn=void (__cdecl*)(LumeMaterialHandle);
using LumeMaterialInspectFn=int (__cdecl*)(LumeMaterialHandle,LumeMaterialStatus*);
using LumeMaterialStatisticsFn=int (__cdecl*)(LumeMaterialStatisticsData*);
// Optional direct wallpaper pixel feed (32bpp top-down PBGRA/BGRA) so desktop
// widgets can sample the 1/4-res Dual Kawase blur without WGC when available.
// Pass pixels=nullptr to clear a display's wallpaper feed. Any thread.
using LumeMaterialSetWallpaperFn=int (__cdecl*)(uint64_t displayId,const RECT* bounds,
    const uint32_t* pixels,uint32_t width,uint32_t height,uint32_t canvasWidth,
    uint32_t canvasHeight,uint32_t generation);
// The controls of liquid glass, in the units of the liquid-glass-studio panel.
// One set per scope: the surfaces attached with that studioScope use it and
// redraw when it changes. A scope that was never set uses the defaults.
struct LumeStudioSettings {
    uint32_t size;
    float refThickness;   // 1..80 CSS px
    float refFactor;      // 1..4
    float refDistance;    // 0..0.2
    float refDispersion;  // 0..50
    float tintRed,tintGreen,tintBlue; // 0..255
    float tintAlpha;      // 0..1
    float blurRadius;     // 1..200 device px
    uint32_t blurEdge;    // 0: keep the refracting edge sharp, 1: blur it too
    float glareAngle;     // -180..180 degrees
    float glareFactor;    // 0..120
    float glareRange,glareHardness,glareConvergence,glareOppositeFactor; // 0..100
    float fresnelFactor,fresnelRange,fresnelHardness; // 0..100
    float darkEdgeFactor; // 0..100
    float darkEdgeWidth;  // 0..10 CSS px
    float darkEdgeRange,darkEdgeFade; // 0..100
    float darkEdgeSoftness; // 0..5 CSS px
    float darkEdgeLighting; // 0..100
    float shadowFactor;   // 0..100
    float shadowExpand;   // 2..100 CSS px
    float shadowX,shadowY; // -20..20 CSS px
    // 磨砂玻璃 (frosted 1) reads only these: how much of the wallpaper's
    // colour the pane takes on, how far it blurs, how light it is. 0..100.
    float frostTint,frostBlur,frostBrightness;
};
// The defaults of the liquid-glass-studio panel, except the dark edge strength
// (30 here, 60 there).
inline constexpr LumeStudioSettings LumeStudioSettingsDefaults={
    sizeof(LumeStudioSettings),20.f,1.4f,.05f,7.f,255.f,255.f,255.f,0.f,1.f,1u,
    0.f,90.f,30.f,20.f,50.f,80.f,20.f,30.f,20.f,30.f,1.f,75.f,67.f,0.f,25.f,15.f,25.f,0.f,-10.f,70.f,60.f,50.f};
// Null restores the defaults of the scope. Values outside the ranges above are
// clamped. Returns 0 when the structure size is not understood. Any thread.
using LumeMaterialSetStudioSettingsFn=int (__cdecl*)(uint32_t scope,const LumeStudioSettings*);
