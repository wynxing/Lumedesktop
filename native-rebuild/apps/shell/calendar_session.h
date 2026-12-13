#pragma once
#include "core/calendar/calendar_preferences_store.h"
#include "core/ui/calendar_page_state.h"
#include "platform/windows/calendar_runtime.h"
#include "platform/windows/local_settings_file_store.h"
#include "apps/shell/todo_session.h"
#include "apps/shell/material_selection_request.h"
#include <functional>
#include <optional>

namespace lume::shell {
// One calendar owns its persistence, controller, native surface and modal editor.
// Notifications only carry a page state and whether settings needs attention.
class CalendarSession final {
public:
    using Notify = std::function<void(const std::wstring&,bool)>;
    CalendarSession(HINSTANCE instance,std::string path,Notify notify,std::function<void()> openSettings,
                    std::shared_ptr<TodoSession> todos={},settings::IFileStore* files=nullptr);
    ~CalendarSession();
    CalendarSession(const CalendarSession&) = delete;
    CalendarSession& operator=(const CalendarSession&) = delete;
    bool Restore();
    void SetMaterialSelectionHandler(MaterialSelectionHandler);
    std::optional<std::wstring> HandlePage(ui::PageCommand command,HWND owner);
    void HandleNative(calendar::Action action);
    std::wstring State(ui::CalendarPageResult result=ui::CalendarPageResult::Snapshot) const;
    void RefreshTodos(){if(runtime_.IsRunning())runtime_.RefreshTodos();}
    void SetWeather(platform::windows::CalendarWeather weather){runtime_.SetWeather(std::move(weather));}
    void SetWeatherConsumer(std::function<void(bool)>);
    // Whether this calendar shows the weather right now (样式四 while running).
    bool WeatherRequested() const { return weatherRequested_; }
    // 新建日历 in the right-click menu.
    void SetCreateHandler(std::function<void()> handler) { create_=std::move(handler); }
    // Whose glass settings and corner radius this calendar uses (glass_scope.h).
    void SetGlassScope(uint32_t scope) { runtime_.SetGlassScope(scope); }
    void CancelEditor();
    void Shutdown();
    bool OpenTodo(const std::string& taskId);
    bool Running() const { return controller_.Running(); }
    HWND Handle() const { return runtime_.Handle(); }
    const calendar::Preferences& Snapshot() const { return controller_.Snapshot(); }
    calendar::LoadStatus LoadStatus() const { return loaded_.status; }
private:
    bool Apply(calendar::Action action);
    void SyncWeatherConsumer();
    std::wstring EditColor(ui::PageCommand command,HWND owner);
    std::string path_;
    Notify notify_;
    std::function<void()> openSettings_;
    MaterialSelectionHandler materialSelection_;
    platform::windows::LocalSettingsFileStore localFiles_;
    settings::IFileStore& files_;
    calendar::CalendarPreferencesStore store_{files_};
    calendar::PreferencesLoadResult loaded_;
    std::shared_ptr<TodoSession> todos_;
    platform::windows::NativeCalendarRuntime runtime_;
    calendar::CalendarController controller_;
    bool stopped_=false,editing_=false;
    unsigned long long editorEpoch_=0;
    std::function<void(bool)> weatherConsumer_;
    bool weatherRequested_=false;
    std::function<void()> create_;
};
}
