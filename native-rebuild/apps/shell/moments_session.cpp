#include "apps/shell/moments_session.h"
#include "apps/shell/widget_shell.h"
#include "platform/windows/moments/moments_player.h"
#include "platform/windows/widget_ui/LumeWidgetMenu.h"
#include "platform/windows/widget_ui/widget_corner.h"
#include "vendor/nlohmann/json.hpp"
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <atomic>
#include <cmath>
#include <random>
#include <utility>
namespace lume::shell {
using namespace platform::windows;
namespace {
constexpr UINT_PTR kTick=0x7103;
// 样式一 is the 400x190 strip by default, 样式二 the 190x190 square by default. Either can be
// resized afterwards; the picture always fills the window.
constexpr int kStyles=2;
constexpr bool IsSquare(int style){return style==2;}
constexpr int kDefaultInterval=8,kShortestInterval=3,kLongestInterval=600;
struct Stored {
    std::vector<std::wstring> items;
    int style=1;
    int interval=kDefaultInterval;  // Seconds a photo stays when there are several.
    bool shuffle=false;
};
std::string Utf8(const std::wstring& text){
    if(text.empty())return {};
    const int size=WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
    std::string out(static_cast<std::size_t>(std::max(0,size)),'\0');
    if(size>0)WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),out.data(),size,nullptr,nullptr);
    return out;
}
std::wstring Wide(const std::string& text){
    if(text.empty())return {};
    const int size=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),nullptr,0);
    std::wstring out(static_cast<std::size_t>(std::max(0,size)),L'\0');
    if(size>0)MultiByteToWideChar(CP_UTF8,0,text.data(),static_cast<int>(text.size()),out.data(),size);
    return out;
}
bool SamePath(const std::wstring& a,const std::wstring& b){
    return CompareStringOrdinal(a.c_str(),static_cast<int>(a.size()),b.c_str(),static_cast<int>(b.size()),TRUE)==CSTR_EQUAL;
}
Stored Load(settings::IFileStore& files,const std::string& path){
    Stored stored;std::string text;
    if(path.empty()||!files.ReadBounded(path,256*1024,text))return stored;
    const auto json=nlohmann::json::parse(text,nullptr,false);
    if(!json.is_object())return stored;
    const auto number=[&](const char* key,int low,int high,int& out){
        const auto found=json.find(key);
        if(found!=json.end()&&found->is_number_integer()&&*found>=low&&*found<=high)out=found->get<int>();
    };
    number("style",1,kStyles,stored.style);number("interval",kShortestInterval,kLongestInterval,stored.interval);
    if(const auto found=json.find("shuffle");found!=json.end()&&found->is_boolean())stored.shuffle=found->get<bool>();
    if(const auto found=json.find("items");found!=json.end()&&found->is_array())for(const auto& item:*found){
        if(!item.is_string()||stored.items.size()>=MomentsSession::Limit)continue;
        auto file=Wide(item.get<std::string>());
        if(!file.empty()&&file.size()<32768&&MomentsSupported(file))stored.items.push_back(std::move(file));
    }
    return stored;
}
bool Save(settings::IFileStore& files,const std::string& path,const Stored& stored){
    if(path.empty())return true;
    auto items=nlohmann::json::array();
    for(const auto& item:stored.items)items.push_back(Utf8(item));
    const nlohmann::json json{{"version",1},{"style",stored.style},{"interval",stored.interval},{"shuffle",stored.shuffle},{"items",std::move(items)}};
    const auto pending=path+".tmp";
    if(files.Write(pending,json.dump())&&files.Rename(pending,path))return true;
    files.Remove(pending);return false;
}
// A JSON string literal of UTF-16 text.
std::wstring Quoted(const std::wstring& text){
    std::wstring out=L"\"";
    for(const wchar_t ch:text){
        if(ch==L'"'||ch==L'\\'){out+=L'\\';out+=ch;}
        else if(ch<0x20){wchar_t code[8]{};swprintf_s(code,L"\\u%04x",static_cast<unsigned>(ch));out+=code;}
        else out+=ch;
    }
    return out+L"\"";
}
std::wstring FileName(const std::wstring& path){
    const auto slash=path.find_last_of(L"\\/");
    return slash==std::wstring::npos?path:path.substr(slash+1);
}
// The system's file chooser, for several photos and videos at once.
std::vector<std::wstring> ChooseFiles(HWND owner){
    std::vector<std::wstring> chosen;
    IFileOpenDialog* dialog=nullptr;
    if(FAILED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog))))return chosen;
    const COMDLG_FILTERSPEC filters[]{
        {L"照片和视频",L"*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.webp;*.tif;*.tiff;*.heic;*.heif;*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm"},
        {L"照片",L"*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.webp;*.tif;*.tiff;*.heic;*.heif"},
        {L"视频",L"*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm"}};
    dialog->SetOptions(FOS_FILEMUSTEXIST|FOS_PATHMUSTEXIST|FOS_FORCEFILESYSTEM|FOS_ALLOWMULTISELECT|FOS_DONTADDTORECENT);
    dialog->SetFileTypes(static_cast<UINT>(std::size(filters)),filters);
    dialog->SetTitle(L"添加照片或视频");
    IShellItemArray* results=nullptr;
    if(SUCCEEDED(dialog->Show(owner))&&SUCCEEDED(dialog->GetResults(&results))){
        DWORD count=0;results->GetCount(&count);
        for(DWORD index=0;index<count;++index){
            IShellItem* item=nullptr;PWSTR path=nullptr;
            if(SUCCEEDED(results->GetItemAt(index,&item))){
                if(SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&path))){chosen.emplace_back(path);CoTaskMemFree(path);}
                item->Release();
            }
        }
        results->Release();
    }
    dialog->Release();
    return chosen;
}
const std::vector<std::wstring> kStyleNames{L"样式一",L"样式二"};
// The picture an empty widget shows, installed beside the pages. Empty when
// the installation has none; the widget then shows its add button alone.
std::wstring CoverPath(){
    wchar_t module[32768]{};
    const DWORD length=GetModuleFileNameW(nullptr,module,32768);
    if(!length||length>=32768)return {};
    std::wstring path(module,length);
    const auto slash=path.find_last_of(L"\\/");
    if(slash==std::wstring::npos)return {};
    path.resize(slash+1);path+=L"ui\\assets\\moments\\cover.jpg";
    const DWORD attributes=GetFileAttributesW(path.c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES&&!(attributes&FILE_ATTRIBUTE_DIRECTORY)?path:std::wstring{};
}
}
struct MomentsSession::Impl{
    Impl(HINSTANCE instance,std::string path,Notify notify,std::function<void()> settings,settings::IFileStore* files):
        player([this]{
            const HWND hwnd=target.load();
            if(hwnd&&!pending.exchange(true)&&!PostMessageW(hwnd,NativeWidgetWindow::UpdateMessage,0,0))pending=false;
        }),
        shell(instance,std::move(path),std::move(notify),std::move(settings),files,Ports()),
        filePath(shell.Path().empty()?std::string{}:shell.Path()+".media"),stored(Load(shell.Files(),filePath)),
        random(static_cast<unsigned>(GetTickCount64())),cover(CoverPath()){}
    WidgetShellPorts Ports(){
        WidgetShellPorts ports;
        ports.descriptor=&widget::DescriptorFor(widget::WidgetKind::Moments);
        ports.enable=ui::PageCommand::MomentsEnable;ports.disable=ui::PageCommand::MomentsDisable;
        ports.liquid=ui::PageCommand::MomentsLiquidGlass;ports.frosted=ui::PageCommand::MomentsFrostedGlass;ports.none=ui::PageCommand::MomentsMaterialNone;
        ports.reset=ui::PageCommand::MomentsReset;
        ports.dropFiles=true;
        ports.draw=[this](WidgetCanvas& canvas,float w,float h){Draw(canvas,w,h);};
        ports.menu=[this](HWND owner,POINT point,const widget::Preferences& prefs,bool canCreate){
            return LumeWidgetMenu::ShowPanel(owner,point,{},L"时光样式",kStyleNames,stored.style,prefs.frosted,prefs.locked,canCreate?L"新建时光":nullptr,prefs.transparent);
        };
        ports.command=[this](UINT command){
            if(command>=LumeWidgetMenu::PanelStyleCommand&&command<LumeWidgetMenu::PanelStyleCommand+kStyles){
                const bool ok=ApplyStyle(static_cast<int>(command-LumeWidgetMenu::PanelStyleCommand)+1);shell.Notify_(!ok);
            }
        };
        ports.square=[this]{return IsSquare(stored.style);};
        ports.interactiveAt=[this](float x,float y){return stored.items.empty()&&ButtonShown()&&OnAdd(x,y);};
        ports.event=[this](HWND hwnd,UINT message,WPARAM w,LPARAM l){return Event(hwnd,message,w,l);};
        ports.update=[this]{pending=false;shell.Paint();};
        ports.visible=[this](bool shown){visible=shown;if(shown)Present();else Rest();};
        ports.running=[this](bool on){
            const HWND hwnd=shell.Handle();
            target=on?hwnd:nullptr;
            if(hwnd){if(on)SetTimer(hwnd,kTick,1000,nullptr);else KillTimer(hwnd,kTick);}
            if(on){elapsed=0;Present();}else Rest();
        };
        ports.extra=[this]{return Extra();};
        ports.resetOwn=[this]{
            auto next=stored;next.interval=kDefaultInterval;next.shuffle=false;
            return Store(next);
        };
        return ports;
    }
    // The button of an empty widget, in the middle.
    WidgetRect AddButton()const{return {(width-136)/2,(height-30)/2,136,30};}
    bool OnAdd(float x,float y)const{
        const auto r=AddButton();
        return x>=r.x&&y>=r.y&&x<r.x+r.width&&y<r.y+r.height;
    }
    void Draw(WidgetCanvas& canvas,float w,float h){
        width=w;height=h;
        Present();  // The size or the corner may have changed.
        const auto frame=player.Frame();
        if(frame)canvas.ImageFrame(frame,{0,0,w,h});
        if(stored.items.empty()){
            // Over the cover the button comes with the pointer; without a
            // cover it is all there is.
            covered=frame!=nullptr;
            if(!ButtonShown())return;
            const auto r=AddButton();
            if(covered)canvas.Rounded(r,r.height/2,0x000000,pressed?.7f:hover?.6f:.48f);
            else canvas.Rounded(r,r.height/2,0xffffff,pressed?.3f:hover?.22f:.14f);
            canvas.Text(L"添加照片或视频",{r.x,r.y+6,r.width,r.height-12},12,0xffffff,.95f,true,WidgetTextAlign::Center);
            return;
        }
        if(frame)return;
        if(player.Failed())canvas.Text(L"无法显示这个文件",{8,(h-18)/2,w-16,18},12,0xffffff,.8f,false,WidgetTextAlign::Center);
    }
    bool ButtonShown()const{return !covered||inside||pressed;}
    // Nothing is decoded while the widget is closed or out of view.
    void Rest(){player.Stop();requested={};}
    // Asks the player for the file on show at the widget's size in pixels.
    void Present(){
        const HWND hwnd=shell.Handle();
        if(!hwnd||!visible||(stored.items.empty()&&cover.empty())){Rest();return;}
        if(index>=stored.items.size())index=0;
        const float scale=static_cast<float>(std::max(48u,GetDpiForWindow(hwnd)))/96;
        const float corner=std::min(widget_corner::Resolve(shell.GlassScope(),22.f),std::min(width,height)/2);
        Wanted next{stored.items.empty()?cover:stored.items[index],static_cast<unsigned>(std::max(1L,std::lround(width*scale))),
            static_cast<unsigned>(std::max(1L,std::lround(height*scale))),corner*scale};
        if(next.path==requested.path&&next.width==requested.width&&next.height==requested.height&&next.radius==requested.radius)return;
        requested=next;
        player.Show(next.path,next.width,next.height,next.radius);
    }
    std::optional<LRESULT> Event(HWND hwnd,UINT message,WPARAM w,LPARAM l){
        if(message==WM_TIMER){if(w!=kTick)return {};Tick(1);return 0;}
        if(message==WM_DROPFILES){
            const auto drop=reinterpret_cast<HDROP>(w);
            std::vector<std::wstring> paths;
            const UINT count=std::min<UINT>(DragQueryFileW(drop,0xffffffff,nullptr,0),512);
            for(UINT i=0;i<count;++i){
                const UINT length=DragQueryFileW(drop,i,nullptr,0);
                if(!length||length>32767)continue;
                std::wstring value(length+1,L'\0');
                if(DragQueryFileW(drop,i,value.data(),length+1)!=length)continue;
                value.resize(length);paths.push_back(std::move(value));
            }
            DragFinish(drop);
            if(!shell.Busy()&&Add(paths))shell.Notify_();
            return 0;
        }
        // An empty widget has one button; with pictures the whole of it is for dragging.
        if(!stored.items.empty())return {};
        if(message!=WM_LBUTTONDOWN&&message!=WM_LBUTTONUP&&message!=WM_MOUSEMOVE&&message!=WM_MOUSELEAVE&&
           message!=WM_CAPTURECHANGED&&message!=WM_LBUTTONDBLCLK)return {};
        const float scale=96.f/static_cast<float>(std::max(48u,GetDpiForWindow(hwnd)));
        const bool over=message!=WM_MOUSELEAVE&&message!=WM_CAPTURECHANGED&&
            OnAdd(static_cast<float>(GET_X_LPARAM(l))*scale,static_cast<float>(GET_Y_LPARAM(l))*scale);
        if(message==WM_MOUSEMOVE||message==WM_MOUSELEAVE){
            const bool entered=message==WM_MOUSEMOVE;
            if(over!=hover||entered!=inside){hover=over;inside=entered;shell.Paint();}
            return {};
        }
        if(message==WM_CAPTURECHANGED){if(pressed){pressed=false;shell.Paint();}return {};}
        if(message==WM_LBUTTONDOWN||message==WM_LBUTTONDBLCLK){
            if(!over||!ButtonShown())return {};
            pressed=true;SetCapture(hwnd);shell.Paint();return 0;
        }
        if(!pressed)return {};
        pressed=false;
        if(GetCapture()==hwnd)ReleaseCapture();
        shell.Paint();
        if(over){
            const auto chosen=ChooseFiles(hwnd);
            if(!shell.Busy()&&Add(chosen))shell.Notify_();
        }
        return 0;
    }
    // Once a second while the widget runs: with several files, on to the next
    // when a photo has had its time or a video has played through.
    void Tick(unsigned seconds){
        if(!shell.Running()||!visible||stored.items.size()<2)return;
        elapsed+=seconds;
        if(index>=stored.items.size())index=0;
        const bool over=player.Failed()?elapsed>=2:MomentsIsVideo(stored.items[index])?player.Plays()>0:elapsed>=static_cast<unsigned>(stored.interval);
        if(!over)return;
        const auto count=stored.items.size();
        if(stored.shuffle){
            // Any of the others.
            const auto step=std::uniform_int_distribution<std::size_t>(1,count-1)(random);
            index=(index+step)%count;
        }else index=(index+1)%count;
        elapsed=0;Present();
    }
    std::wstring Extra()const{
        std::wstring items=L"[";
        for(std::size_t i=0;i<stored.items.size();++i){
            if(i)items+=L',';
            items+=L"{\"name\":"+Quoted(FileName(stored.items[i]))+L",\"video\":"+(MomentsIsVideo(stored.items[i])?L"true":L"false")+L"}";
        }
        return L",\"style\":\""+std::to_wstring(stored.style)+L"\",\"interval\":"+std::to_wstring(stored.interval)+
            L",\"shuffle\":"+(stored.shuffle?L"true":L"false")+L",\"items\":"+items+L"]";
    }
    bool Store(const Stored& next){
        if(!Save(shell.Files(),filePath,next)){shell.SetError(L"save");return false;}
        stored=next;shell.SetError({});return true;
    }
    bool ApplyStyle(int style){
        if(style==stored.style)return true;
        const bool shape=IsSquare(style)!=IsSquare(stored.style);
        auto next=stored;next.style=style;
        if(!Store(next))return false;
        if(shape)return shell.Refit();
        shell.Paint();return true;
    }
    // The list changed: show what is on show now.
    void Listed(){
        if(index>=stored.items.size())index=0;
        elapsed=0;hover=pressed=false;
        Present();shell.Paint();
    }
    bool Add(const std::vector<std::wstring>& paths){
        auto next=stored;bool added=false;
        for(const auto& path:paths){
            if(next.items.size()>=Limit)break;
            if(path.empty()||!MomentsSupported(path))continue;
            bool known=false;
            for(const auto& item:next.items)if(SamePath(item,path)){known=true;break;}
            if(known)continue;
            next.items.push_back(path);added=true;
        }
        if(!added)return false;
        // The first of the new ones is shown at once.
        const auto first=stored.items.size();
        if(!Store(next))return false;
        index=first;Listed();return true;
    }
    bool Remove(std::size_t which){
        if(which>=stored.items.size())return false;
        auto next=stored;next.items.erase(next.items.begin()+static_cast<std::ptrdiff_t>(which));
        if(!Store(next))return false;
        if(which<index)--index;
        Listed();return true;
    }
    std::optional<std::wstring> HandlePage(ui::PageCommand command,HWND owner){
        using C=ui::PageCommand;
        if(shell.Busy())return {};
        const auto in=[&](C first,C last){return command>=first&&command<=last;};
        const auto offset=[&](C first){return static_cast<int>(command)-static_cast<int>(first);};
        if(in(C::MomentsStyleFirst,C::MomentsStyleLast))return shell.State(true,ApplyStyle(offset(C::MomentsStyleFirst)+1));
        if(command==C::MomentsAdd){
            if(!owner||!IsWindow(owner))return shell.State();
            const auto chosen=ChooseFiles(owner);
            if(shell.Busy()||chosen.empty())return shell.State();
            return shell.State(true,Add(chosen));
        }
        if(in(C::MomentsRemoveFirst,C::MomentsRemoveLast))return shell.State(true,Remove(static_cast<std::size_t>(offset(C::MomentsRemoveFirst))));
        auto next=stored;
        if(command==C::MomentsClear){
            if(stored.items.empty())return shell.State();
            next.items.clear();
            const bool saved=Store(next);if(saved)Listed();
            return shell.State(true,saved);
        }
        if(in(C::MomentsIntervalFirst,C::MomentsIntervalLast))next.interval=kShortestInterval+offset(C::MomentsIntervalFirst);
        else if(command==C::MomentsShuffleOn||command==C::MomentsShuffleOff)next.shuffle=command==C::MomentsShuffleOn;
        else return shell.HandlePage(command);
        return shell.State(true,Store(next));
    }
    struct Wanted { std::wstring path; unsigned width=0,height=0; float radius=0; };
    std::atomic<HWND> target{nullptr};std::atomic<bool> pending{false};
    MomentsPlayer player;  // Before the shell: the window goes first, then the player's thread.
    float width=400,height=190;
    bool visible=true,hover=false,pressed=false;
    // An empty widget: whether the cover is on show, and the pointer over it.
    bool covered=false,inside=false;
    std::size_t index=0;unsigned elapsed=0;
    Wanted requested;
    WidgetShell shell;
    std::string filePath;Stored stored;
    std::mt19937 random;
    std::wstring cover;
};
MomentsSession::MomentsSession(HINSTANCE instance,std::string path,Notify notify,std::function<void()> settings,settings::IFileStore* files):
    impl_(std::make_unique<Impl>(instance,std::move(path),std::move(notify),std::move(settings),files)){}
MomentsSession::~MomentsSession(){impl_->shell.Shutdown();}
bool MomentsSession::Restore(){return impl_->shell.Restore();}
void MomentsSession::SetMaterialSelectionHandler(MaterialSelectionHandler handler){impl_->shell.SetMaterialSelectionHandler(std::move(handler));}
void MomentsSession::SetCreateHandler(std::function<void()> handler){impl_->shell.SetCreateHandler(std::move(handler));}
void MomentsSession::SetGlassScope(uint32_t scope){impl_->shell.SetGlassScope(scope);}
std::optional<std::wstring> MomentsSession::HandlePage(ui::PageCommand command,HWND owner){return impl_->HandlePage(command,owner);}
std::wstring MomentsSession::State()const{return impl_->shell.State();}
void MomentsSession::Shutdown(){impl_->shell.Shutdown();}
bool MomentsSession::Running()const{return impl_->shell.Running();}
HWND MomentsSession::Handle()const{return impl_->shell.Handle();}
const widget::Preferences& MomentsSession::Snapshot()const{return impl_->shell.Preferences();}
bool MomentsSession::Add(const std::vector<std::wstring>& paths){return !impl_->shell.Busy()&&impl_->Add(paths);}
const std::vector<std::wstring>& MomentsSession::Items()const{return impl_->stored.items;}
std::size_t MomentsSession::Current()const{return impl_->index<impl_->stored.items.size()?impl_->index:0;}
void MomentsSession::TickForTest(unsigned seconds){impl_->Tick(seconds);}
}
