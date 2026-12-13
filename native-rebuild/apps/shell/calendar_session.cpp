#include "apps/shell/calendar_session.h"
#include "apps/shell/picker_graphics.h"
#include <utility>
#include <algorithm>

namespace lume::shell {
CalendarSession::CalendarSession(HINSTANCE instance,std::string path,Notify notify,std::function<void()> openSettings,
                                 std::shared_ptr<TodoSession> todos,settings::IFileStore* files)
    : path_(std::move(path)),notify_(std::move(notify)),openSettings_(std::move(openSettings)),
      files_(files?*files:localFiles_),
      loaded_(store_.Load(path_)),todos_(todos?std::move(todos):std::make_shared<TodoSession>(path_)),runtime_(instance,[this](calendar::Action action){HandleNative(action);},
          [this]{if(!stopped_ && openSettings_) openSettings_();}),
      controller_(loaded_.value,runtime_,[this](const calendar::Preferences& value){
          if(stopped_ || !store_.Save(path_,value)) return false;
          loaded_.status=calendar::LoadStatus::Loaded;
          loaded_.error=calendar::LoadError::None;
          return true;
      }) {runtime_.BindTodos(todos_->Port());
          runtime_.SetMaterialChanged([this]{if(!stopped_&&notify_)notify_(State(),false);});}
CalendarSession::~CalendarSession() { Shutdown(); }
bool CalendarSession::Restore() {
    if(stopped_)return false;
    const bool ok=controller_.Restore();SyncWeatherConsumer();return ok;
}
void CalendarSession::SetWeatherConsumer(std::function<void(bool)> consumer) {
    weatherConsumer_=std::move(consumer);weatherRequested_=false;SyncWeatherConsumer();
}
void CalendarSession::SyncWeatherConsumer() {
    const bool wanted=!stopped_&&controller_.Running()&&controller_.Snapshot().theme==calendar::Theme::Island;
    if(wanted==weatherRequested_)return;
    weatherRequested_=wanted;if(weatherConsumer_)weatherConsumer_(wanted);
}
void CalendarSession::SetMaterialSelectionHandler(MaterialSelectionHandler handler) { materialSelection_=std::move(handler); }
bool CalendarSession::Apply(calendar::Action action) {
    if(stopped_)return false;
    const bool ok=controller_.Handle(action);SyncWeatherConsumer();return ok;
}
std::wstring CalendarSession::State(ui::CalendarPageResult result) const {
    auto state=ui::CalendarPageState(controller_,loaded_.status,result);
    const auto material=runtime_.MaterialState();
    const wchar_t* status=material==platform::windows::WidgetMaterialState::Ready?L"native-ready":
        material==platform::windows::WidgetMaterialState::Starting?L"native-starting":
        material==platform::windows::WidgetMaterialState::Detached?L"inactive":L"transparent-fallback";
    const auto offset=state.find(L"transparent-fallback");
    if(offset!=std::wstring::npos)state.replace(offset,std::wstring_view(L"transparent-fallback").size(),status);
    return state;
}
std::optional<std::wstring> CalendarSession::HandlePage(ui::PageCommand command,HWND owner) {
    if(stopped_ || editing_) return std::nullopt;
    if(command==ui::PageCommand::Ready) return State();
    if(command==ui::PageCommand::CalendarTextColor || command==ui::PageCommand::CalendarHighlightColor || command==ui::PageCommand::CalendarPanelColor)
        return EditColor(command,owner);
    if(const auto action=ui::CalendarActionForPage(command)) {
        Apply(*action);
        return State(ui::CalendarPageResult::Applied);
    }
    return std::nullopt;
}
void CalendarSession::HandleNative(calendar::Action action) {
    // Bounds can arrive from initial placement while a native editor pumps messages.
    // Do not save, clear an existing error, or acknowledge that pending page command.
    // Recovery likewise stays read-only until an explicit user action saves it.
    if(stopped_ || editing_ || (action.type==calendar::ActionType::Bounds && action.automatic && loaded_.status!=calendar::LoadStatus::Loaded)) return;
    if(action.type==calendar::ActionType::Create) { if(const auto another=create_) another(); return; }
    const auto request=materialSelection_;
    if(request&&action.type==calendar::ActionType::Material) {
        const auto command=action.value==static_cast<int>(calendar::Material::LiquidGlass)?ui::PageCommand::CalendarLiquidGlass:
            action.value==static_cast<int>(calendar::Material::FrostedGlass)?ui::PageCommand::CalendarFrostedGlass:
            action.value==static_cast<int>(calendar::Material::Solid)?ui::PageCommand::CalendarSolid:action.value==static_cast<int>(calendar::Material::None)?ui::PageCommand::CalendarMaterialNone:ui::PageCommand::Invalid;
        if(command!=ui::PageCommand::Invalid){request(command,runtime_.Handle());return;}
    }
    const bool ok=Apply(action);
    const auto notify=notify_;
    if(notify) notify(State(ui::CalendarPageResult::Applied),!ok);
}
std::wstring CalendarSession::EditColor(ui::PageCommand command,HWND owner) {
    if(!owner || !IsWindow(owner)) return State(ui::CalendarPageResult::Cancelled);
    PickerGraphics graphics;
    if(!graphics.Ready()) return State(ui::CalendarPageResult::Cancelled);
    const auto& preferences=controller_.Snapshot();
    const auto original=command==ui::PageCommand::CalendarTextColor?preferences.TextColor():
        command==ui::PageCommand::CalendarPanelColor?preferences.PanelColor():preferences.HighlightColor();
    LumeWidgetColor color{static_cast<BYTE>((original.rgb>>16)&255),static_cast<BYTE>((original.rgb>>8)&255),
        static_cast<BYTE>(original.rgb&255),static_cast<BYTE>(original.alpha)};
    editing_=true;
    const auto epoch=++editorEpoch_;
    const HWND surface=runtime_.Handle();
    const bool enableSurface=surface && IsWindowEnabled(surface);
    if(enableSurface) EnableWindow(surface,FALSE);
    const bool accepted=LumeWidgetColorPicker::Show(owner,color);
    editing_=false;
    if(enableSurface && IsWindow(surface)) EnableWindow(surface,TRUE);
    if(!accepted || stopped_ || epoch!=editorEpoch_ || !IsWindow(owner)) return State(ui::CalendarPageResult::Cancelled);
    const int rgb=(static_cast<int>(color.red)<<16)|(static_cast<int>(color.green)<<8)|color.blue;
    const auto action=command==ui::PageCommand::CalendarTextColor?calendar::ActionType::TextColor:
        command==ui::PageCommand::CalendarPanelColor?calendar::ActionType::PanelColor:calendar::ActionType::HighlightColor;
    Apply({action,rgb,color.alpha});
    return State(ui::CalendarPageResult::Applied);
}
void CalendarSession::CancelEditor() { ++editorEpoch_;runtime_.CancelTodoEditor(); }
bool CalendarSession::OpenTodo(const std::string& taskId) {
    if(stopped_||editing_)return false;
    const auto snapshot=todos_->Read();
    const auto exists=std::find_if(snapshot.tasks.begin(),snapshot.tasks.end(),[&](const auto& task){return task.id==taskId&&!task.deletedAt;});
    if(exists==snapshot.tasks.end())return false;
    if(!controller_.Running()&&!Apply({calendar::ActionType::Enable,1}))return false;
    const bool opened=runtime_.OpenTodo(taskId);
    const auto notify=notify_;if(notify)notify(State(),!opened);
    return opened;
}
void CalendarSession::Shutdown() {
    if(stopped_) return;
    stopped_=true;CancelEditor();controller_.Shutdown();SyncWeatherConsumer();weatherConsumer_={};
}
}
