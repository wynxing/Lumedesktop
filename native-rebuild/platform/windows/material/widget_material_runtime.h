#pragma once
#include "platform/windows/material/material_api.h"
#include "platform/windows/material/glass_scope.h"

namespace lume::platform::windows {
enum class WidgetMaterialState { Detached, Starting, Ready, TransparentFallback };
// Reusable per-window lease; GPU devices and WGC sessions are shared inside the DLL.
class WidgetMaterialRuntime final {
public:
    WidgetMaterialRuntime()=default;
    ~WidgetMaterialRuntime(){Detach();}
    WidgetMaterialRuntime(const WidgetMaterialRuntime&)=delete;
    WidgetMaterialRuntime& operator=(const WidgetMaterialRuntime&)=delete;
    bool Attach(const LumeMaterialParameters&);
    bool Update(const LumeMaterialParameters&);
    void Detach();
    WidgetMaterialState State() const;
    LumeMaterialStatus Status() const;
    // The liquid glass settings of one scope (LumeMaterialParameters::studioScope),
    // for the surfaces attached now and later. Null restores the defaults. Any thread.
    static void SetStudioSettings(uint32_t scope,const LumeStudioSettings*);
    // Publish or clear a desktop wallpaper frame for shared Kawase blur sampling.
    static void SetWallpaper(uint64_t displayId,const RECT& bounds,const uint32_t* pixels,
        uint32_t width,uint32_t height,uint32_t canvasWidth,uint32_t canvasHeight,uint32_t generation);
    static void ClearWallpaper(uint64_t displayId);
private:
    HMODULE module_=nullptr;
    LumeMaterialHandle handle_=0;
    LumeMaterialUpdateFn update_=nullptr;
    LumeMaterialDetachFn detach_=nullptr;
    LumeMaterialInspectFn inspect_=nullptr;
    LumeMaterialParameters parameters_{};
    DWORD loadError_=0;
    bool attempted_=false;
    mutable bool diagnosticSeen_=false;
    mutable LumeMaterialStatus diagnosticPrevious_{};
    void RecordStatus(const LumeMaterialStatus&) const;
};
}
