module;
#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <X11/extensions/shape.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/XKBlib.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

export module Gui;

import Features;
import Logger;

namespace gui_detail {

struct GuiState {
    std::atomic<bool> stop{false};
    std::atomic<bool> running{false};
    std::thread       thread;
};

GuiState& State() {
    static GuiState s;
    return s;
}

// ── helpers ───────────────────────────────────────────────────────────
Window ActiveTopLevel(Display* display, Window root) {
    Window focused = None;
    int revert = RevertToParent;
    XGetInputFocus(display, &focused, &revert);
    if (focused == None || focused == PointerRoot || focused == root) {
        const Atom active = XInternAtom(display, "_NET_ACTIVE_WINDOW", True);
        if (active != None) {
            Atom actual = None; int format = 0; unsigned long count = 0; unsigned long remaining = 0;
            unsigned char* data = nullptr;
            if (XGetWindowProperty(display, root, active, 0, 1, False, XA_WINDOW, &actual, &format, &count, &remaining, &data) == Success) {
                if (data && count == 1) focused = *reinterpret_cast<Window*>(data);
                if (data) XFree(data);
            }
        }
    }
    if (focused == None || focused == PointerRoot || focused == root) return None;
    Window current = focused;
    for (;;) {
        Window parent = None, rootReturned = None; unsigned int childCount = 0; Window* children = nullptr;
        if (!XQueryTree(display, current, &rootReturned, &parent, &children, &childCount)) return None;
        if (children) XFree(children);
        if (parent == None || parent == rootReturned) return current;
        current = parent;
    }
}

bool LooksLikeCounterStrike(Display* display, Window window) {
    XWindowAttributes attr{};
    if (!window || !XGetWindowAttributes(display, window, &attr) ||
        attr.map_state != IsViewable || attr.width < 320 || attr.height < 200) return false;
    std::string desc;
    char* title = nullptr;
    if (XFetchName(display, window, &title) && title) { desc += title; XFree(title); }
    XClassHint ch{};
    if (XGetClassHint(display, window, &ch)) {
        if (ch.res_name)     { desc += ' '; desc += ch.res_name;     XFree(ch.res_name); }
        if (ch.res_class)    { desc += ' '; desc += ch.res_class;   XFree(ch.res_class); }
    }
    for (char& c : desc) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return desc.find("counter-strike") != std::string::npos ||
           desc.find("counter strike") != std::string::npos ||
           desc.find("cs2")         != std::string::npos;
}

Window FindGameWindow(Display* display, Window root) {
    const Window active = ActiveTopLevel(display, root);
    if (active && LooksLikeCounterStrike(display, active)) return active;
    const Atom cl = XInternAtom(display, "_NET_CLIENT_LIST", True);
    if (cl != None) {
        Atom actual = None; int format = 0; unsigned long count = 0; unsigned long remaining = 0;
        unsigned char* data = nullptr;
        if (XGetWindowProperty(display, root, cl, 0, 1024, False, XA_WINDOW, &actual, &format, &count, &remaining, &data) == Success) {
            const auto* w = reinterpret_cast<Window*>(data);
            for (unsigned long i = 0; i < count; ++i)
                if (LooksLikeCounterStrike(display, w[i])) {
                    const Window selected = w[i];
                    XFree(data);
                    return selected;
                }
            if (data) XFree(data);
        }
    }
    return None;
}

constexpr int W=760, H=554;
struct Option { const char* label; bool FeatureConfig::*flag; };
constexpr Option options[]={
    {"Bunny hop", &FeatureConfig::bhopEnabled}, {"Thirdperson", &FeatureConfig::thirdpersonEnabled},
    {"Custom character", &FeatureConfig::customCharacterEnabled}, {"Sniper crosshair", &FeatureConfig::sniperCrosshair},
    {"No flash", &FeatureConfig::noFlash}, {"No smoke", &FeatureConfig::noSmoke},
    {"No skybox", &FeatureConfig::noSkybox}, {"Fullbright", &FeatureConfig::fullbright},
    {"Only opaque", &FeatureConfig::onlyRenderOpaque}, {"Smoke color", &FeatureConfig::changeSmokeColor},
    {"Glow chams", &FeatureConfig::glowChams}, {"Weapon glow", &FeatureConfig::weaponGlowChams}
};
constexpr int N=std::size(options);
struct Box {
    int x,y,w,h;
    bool hit(int a,int b) const {return a>=x && a<x+w && b>=y && b<y+h;}
};
#include "panel_font.inc"
struct Panel {
    int page=0, edit=-1;
    std::array<KeySym,N> keys{};
    std::array<bool,N> held{};
    std::string status;
    std::filesystem::path path;
    Panel(){
        if(const char* home=std::getenv("HOME")) path=std::filesystem::path(home)/".config/hamzex/menu.keys";
        std::ifstream in(path);
        int i; std::string name;
        while(in>>i>>name) if(i>=0 && i<N) keys[i]=XStringToKeysym(name.c_str());
    }
    void save(){
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(),ec);
        auto tmp=path; tmp+=".tmp";
        if(ec || path.empty()){status="Cannot save bindings";return;}
        std::ofstream out(tmp);
        for(int i=0;i<N;i++) if(keys[i]) out<<i<<' '<<XKeysymToString(keys[i])<<'\n';
        out.close();
        if(out) std::filesystem::rename(tmp,path,ec);
        status=(!out || ec)?"Cannot save bindings":"Bindings saved";
    }
    int first()const{return page==1?4:0;}
    int end()const{return page==0?4:N;}
    Box tab(int i)const{return {430+i*104,14,92,54};}
    Box row(int i)const{int pitch=page==0?92:page==1?47:32;return {275,112+(i-first())*pitch,457,pitch};}
    Box bind(int i)const{auto b=row(i);return {b.x+b.w-110,b.y+(b.h-26)/2,100,26};}
    void click(int x,int y,FeatureConfig& cfg){
        for(int i=0;i<3;i++) if(tab(i).hit(x,y)){page=i;edit=-1;status.clear();return;}
        for(int i=first();i<end();i++) if(row(i).hit(x,y)){
            status.clear();
            if(page==2 || bind(i).hit(x,y)) edit=edit==i?-1:i;
            else {edit=-1;auto& flag=cfg.*options[i].flag;flag=!flag;}
            return;
        }
        edit=-1;
    }
    void assign(KeySym k){
        if(edit<0 || !k)return;
        if(k==XK_Escape){edit=-1;status.clear();return;}
        if(k==XK_Home || !XKeysymToString(k)){status="Reserved key";return;}
        if(k==XK_Delete || k==XK_BackSpace)k=0;
        if(k) for(int i=0;i<N;i++) if(i!=edit && keys[i]==k){status="Already assigned";return;}
        keys[edit]=k;held[edit]=true;edit=-1;save();
    }
    bool poll(Display* d,const char* map,bool active,FeatureConfig& cfg){
        bool changed=false;
        for(int i=0;i<N;i++){
            KeyCode code=keys[i]?XKeysymToKeycode(d,keys[i]):0;
            bool down=code && (map[code/8] & (1<<(code%8)));
            if(active && down && !held[i]){auto& flag=cfg.*options[i].flag;flag=!flag;changed=true;}
            held[i]=down;
        }
        return changed;
    }
    void draw(XImage* image,const FeatureConfig& cfg,int mx,int my){
        constexpr int bg=0x080808,ink=0xeeeeee,muted=0xaaaaaa,line=0x292929,accent=0x5C00FF;
        auto rect=[&](Box b,int rgb){
            for(int y=b.y;y<b.y+b.h;y++)
                for(int x=b.x;x<b.x+b.w;x++) XPutPixel(image,x,y,rgb);
        };
        auto label=[&](int x,int y,const std::string& value,int size,int rgb,bool mono=false,bool bold=false,int center=0){
            const auto& face=glyphs[faceIndex(size,mono,bold)];
            auto glyph=[&](unsigned char ch)->const Glyph&{return face[(ch>=32 && ch<127?ch:'?')-32];};
            int width=0;
            for(auto ch:value) width+=glyph(ch).advance;
            const double scale=center && width>center-8 ? double(center-8)/width : 1.;
            if(center) x+=(center-int(width*scale))/2;
            int pen=0;
            for(auto ch:value){
                const auto& g=glyph(ch);
                for(int dy=0;dy<g.h;dy++) for(int dx=0;dx<g.w;dx++){
                    int a=coverage[g.offset+dy*g.w+dx];
                    if(!a)continue;
                    int px=x+int((pen+g.x+dx)*scale),py=y+g.y+dy;
                    if(px<0 || px>=W || py<0 || py>=H)continue;
                    unsigned dst=XGetPixel(image,px,py),out=0;
                    for(int shift:{0,8,16}){
                        unsigned fg=(rgb>>shift)&255,bgChannel=(dst>>shift)&255;
                        out|=((fg*a+bgChannel*(255-a)+127)/255)<<shift;
                    }
                    XPutPixel(image,px,py,out);
                }
                pen+=g.advance;
            }
        };
        rect({0,0,W,H},line);rect({1,1,W-2,H-2},bg);
        rect({28,18,32,32},accent);rect({29,19,30,30},bg);label(28,39,"b_",17,0x9567ff,true,true,32);
        label(73,41,"Bart server",21,ink,false,true);
        const char* names[]={"Movement","Visuals","Keybinds"};
        const char* routes[]={"movement","visuals","keybinds"};
        rect({28,67,W-56,1},line);
        for(int i=0;i<3;i++){auto b=tab(i);bool over=b.hit(mx,my);label(b.x,40,names[i],14,page==i||over?ink:muted,false,page==i,b.w);if(page==i||over)rect({b.x+10,66,b.w-20,2},page==i?accent:muted);}
        int count=0;
        for(int i=first();i<end();i++) count+=page==2?keys[i]!=0:cfg.*options[i].flag;
        label(28,119,"bartserver.eu /",18,0x9567ff,true,true);
        label(27,172,names[page],39,ink,false,true);
        label(29,201,std::string("/")+routes[page],14,muted,true);
        rect({29,238,30,3},accent);
        label(29,277,std::to_string(count)+" / "+std::to_string(end()-first()),24,ink,true,true);
        label(29,300,page==2?"ASSIGNED":"ENABLED",11,muted,true);
        label(275,99,page==2?"ALL SHORTCUTS":"OPTIONS",11,muted,true);label(622,99,"KEYBIND",11,muted,true,false,100);
        for(int i=first();i<end();i++){
            auto b=row(i),k=bind(i);int y=b.y+b.h/2;bool on=cfg.*options[i].flag,over=b.hit(mx,my),editing=edit==i;
            if(over||editing)rect(b,editing?0x1d1036:0x141414);
            rect({b.x,b.y,b.w,1},line);
            std::string number=(i<9?"0":"")+std::to_string(i+1);
            label(b.x+8,y+4,number,11,muted,true);
            if(page!=2){
                rect({b.x+37,y-9,34,18},on?accent:0x383838);
                rect({b.x+(on?56:40),y-6,12,12},on?0xffffff:muted);
            }
            int x=b.x+(page==2?39:85);
            label(x,y+(page==0?-2:5),options[i].label,page==0?19:15,ink,false,page!=2);
            if(page==0){const char* hints[]={"Jump assistance","Camera perspective","Character model","Scope overlay"};label(x,y+18,hints[i],12,muted,true);}
            bool hot=k.hit(mx,my)||(over&&page==2);
            rect(k,editing||hot?accent:keys[i]?0x513283:0x383838);
            if(!editing)rect({k.x+1,k.y+1,k.w-2,k.h-2},hot?0x211337:0x101010);
            const char* name=keys[i]?XKeysymToString(keys[i]):nullptr;
            label(k.x,y+4,editing?"Press key":name?name:"+ Assign",12,editing||hot?0xffffff:name?0xc6acff:muted,true,false,k.w);
        }
        auto last=row(end()-1);rect({last.x,last.y+last.h,last.w,1},line);
        rect({28,H-43,W-56,1},line);label(28,H-17,"HOME",12,ink,true,true);label(71,H-17,"Show / hide",12,muted);
        label(275,H-17,edit>=0?"Esc: cancel   Del: clear":"Click a key to edit",12,muted,true);
        label(560,H-17,status,12,0xc6acff,true,false,170);
    }
};
void Run(GuiState& state) {
    Display* display = XOpenDisplay(nullptr);
    if (!display) {
        ::Logger log;
        log.warn("Gui: XOpenDisplay failed; HOME GUI is unavailable");
        return;
    }
    const int screen = DefaultScreen(display);
    const Window root = RootWindow(display, screen);
    Window gameWindow = None;
    for (int a = 0; a < 25 && !gameWindow; ++a) {
        gameWindow = FindGameWindow(display, root);
        if (!gameWindow) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (!gameWindow) {
        ::Logger log;
        log.warn("Gui: no CS2 window found; internal menu disabled");
        XCloseDisplay(display);
        return;
    }

    XWindowAttributes pa{};
    if (!XGetWindowAttributes(display, gameWindow, &pa)) {
        ::Logger log;
        log.warn("Gui: parent window disappeared before panel creation");
        XCloseDisplay(display);
        return;
    }
    int px=std::max(0,(pa.width-W)/2),py=std::max(0,(pa.height-H)/2);
    Window win=XCreateSimpleWindow(display,gameWindow,px,py,W,H,0,0,0x080808);
    Pixmap buffer=XCreatePixmap(display,win,W,H,pa.depth);
    // crosshair window (sniper)
    constexpr unsigned csz = 17;
    XSetWindowAttributes ca{};
    ca.background_pixmap = None; ca.border_pixel = 0; ca.override_redirect = True;
    const Window chw = XCreateWindow(display, gameWindow, 0, 0, csz, csz, 0, CopyFromParent, InputOutput,
                                     CopyFromParent, CWBackPixmap | CWBorderPixel | CWOverrideRedirect, &ca);

    XSelectInput(display, win, ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask | StructureNotifyMask);
    XSelectInput(display, chw, ExposureMask);
    int se = 0, serr = 0;
    const bool hasShape = XShapeQueryExtension(display, &se, &serr);

    const KeyCode homeCode = XKeysymToKeycode(display, XK_Home);
    XGrabButton(display, 8, AnyModifier, gameWindow, True, ButtonPressMask | ButtonReleaseMask, GrabModeAsync, GrabModeAsync, None, None);
    XFlush(display);

    GC gc  = XCreateGC(display, win, 0, nullptr);
    GC cg  = XCreateGC(display, chw, 0, nullptr);
    XImage* image=XCreateImage(display,pa.visual,pa.depth,ZPixmap,0,nullptr,W,H,32,0);
    if(!image || !(image->data=static_cast<char*>(std::calloc(H,image->bytes_per_line)))){
        if(image) XDestroyImage(image);
        ::Logger log;
        log.warn("Gui: XImage allocation failed");
        XFreeGC(display,cg);
        XFreeGC(display,gc);
        XCloseDisplay(display);
        return;
    }
    std::string rendered;
    Panel panel;
    auto& runtime=FeatureRuntime::Global();
    bool visible=false,left=false,initialShow=true;
    ::Logger guiLog;
    guiLog.info("Gui: embedded panel parent XID=" + std::to_string(gameWindow));
    char previous[32]{};
    XQueryKeymap(display,previous);
    bool lastHome=homeCode && (previous[homeCode/8] & (1<<(homeCode%8)));
    while(!state.stop.load()){
        XGetWindowAttributes(display,gameWindow,&pa);
        int nx=std::max(0,(pa.width-W)/2),ny=std::max(0,(pa.height-H)/2);
        if(nx!=px || ny!=py) XMoveWindow(display,win,px=nx,py=ny);
        XMoveWindow(display,chw,std::max(0,(pa.width-17)/2),std::max(0,(pa.height-17)/2));
        char km[32]{};
        XQueryKeymap(display,km);
        bool focus=ActiveTopLevel(display,root)==gameWindow;
        auto down=[&](KeyCode k){return k && (km[k/8] & (1<<(k%8)));};
        bool home=down(homeCode);
        runtime.Input().homeDown.store(focus && home);
        runtime.Input().vDown.store(focus && !visible && down(XKeysymToKeycode(display,XK_v)));
        const bool ready=pa.map_state==IsViewable && pa.width>1 && pa.height>1;
        if(ready && (initialShow || (focus && home && !lastHome))){
            visible=initialShow || !visible;
            initialShow=false;
            panel.edit=-1;
            left=false;
            if(visible){
                XMapRaised(display,win);
                XWindowAttributes child{};
                if(XGetWindowAttributes(display,win,&child) && child.map_state==IsViewable){
                    if(focus) XSetInputFocus(display,win,RevertToParent,CurrentTime);
                    guiLog.info("Gui: panel mapped inside parent " + std::to_string(pa.width) + "x" + std::to_string(pa.height));
                }else{
                    guiLog.warn("Gui: panel not viewable after map");
                    visible=false;
                }
            }else{
                XUnmapWindow(display,win);
                XSetInputFocus(display,gameWindow,RevertToParent,CurrentTime);
                guiLog.info("Gui: hidden by Home");
            }
        }
        lastHome=home;
        auto cfg=runtime.Snapshot();
        if(panel.poll(display,km,focus && !visible,cfg)) runtime.Update(cfg);
        auto click=[&](int x,int y){
            auto old=cfg; panel.click(x,y,cfg);
            for(auto& o:options) if(old.*o.flag!=cfg.*o.flag){runtime.Update(cfg);break;}
            left=true;
        };
        while(XPending(display)){
            XEvent ev{};XNextEvent(display,&ev);
            if(ev.type==ButtonPress || ev.type==ButtonRelease){
                auto& b=ev.xbutton;
                if(b.button==8) runtime.Input().mouse4Down.store(!visible && ev.type==ButtonPress);
                if(b.button==Button1){
                    if(ev.type==ButtonRelease) left=false;
                    else if(visible && b.window==win && !left) click(b.x,b.y);
                }
            }else if(visible && ev.type==KeyPress && ev.xkey.window==win && panel.edit>=0){
                panel.assign(XLookupKeysym(&ev.xkey,0));
            }
        }
        if(visible){
            Window r,c;int rx,ry,x=-1,y=-1;unsigned mask=0;
            bool pressed=XQueryPointer(display,win,&r,&c,&rx,&ry,&x,&y,&mask) && (mask&Button1Mask);
            if(focus && pressed && !left)click(x,y);
            if(!pressed)left=false;
            if(focus && panel.edit>=0) for(int k=8;k<256;k++){
                if(down(k) && !(previous[k/8]&(1<<(k%8)))){panel.assign(XkbKeycodeToKeysym(display,k,0,0));break;}
            }
            std::string stamp=std::to_string(panel.page)+":"+std::to_string(panel.edit)+":"+panel.status;
            for(int i=0;i<3;i++) stamp+=panel.tab(i).hit(x,y)?'1':'0';
            for(int i=panel.first();i<panel.end();i++){
                stamp+=panel.row(i).hit(x,y)?'1':'0';
                stamp+=panel.bind(i).hit(x,y)?'1':'0';
                stamp+=cfg.*options[i].flag?'1':'0';
                stamp+=":"+std::to_string(panel.keys[i])+";";
            }
            if(stamp!=rendered){
                panel.draw(image,cfg,x,y);
                XPutImage(display,buffer,gc,image,0,0,0,0,W,H);
                rendered=stamp;
            }
            XCopyArea(display,buffer,win,gc,0,0,W,H,0,0);
        }
        std::memcpy(previous,km,sizeof km);
        // sniper crosshair
        const bool chVis = ::FeatureRuntime::Global().SniperCrosshairVisible() && !visible;
        if (chVis && hasShape) {
            XMapRaised(display, chw);
            XClearWindow(display, chw);
            constexpr int cc = 8, a = 5, t = 1;
            XSetForeground(display, cg, WhitePixel(display, screen));
            XFillRectangle(display, chw, cg, 0, cc, a, t);
            XFillRectangle(display, chw, cg, cc+4, cc, a, t);
            XFillRectangle(display, chw, cg, cc, 0, t, a);
            XFillRectangle(display, chw, cg, cc, cc+4, t, a);
            XFillRectangle(display, chw, cg, cc, cc, t, t);
        } else {
            XUnmapWindow(display, chw);
        }
        XFlush(display);
        std::this_thread::sleep_for(std::chrono::milliseconds(12));
    }

    XDestroyImage(image);
    XFreePixmap(display,buffer);
    ::FeatureRuntime::Global().Input().homeDown.store(false);
    ::FeatureRuntime::Global().Input().vDown.store(false);
    ::FeatureRuntime::Global().Input().mouse4Down.store(false);
    XUngrabButton(display, 8, AnyModifier, gameWindow);
    if (visible) XUnmapWindow(display, win);
    XUnmapWindow(display, chw);
    XFreeGC(display, cg);
    XFreeGC(display, gc);
    XDestroyWindow(display, win);
    XDestroyWindow(display, chw);
    XCloseDisplay(display);
}

} // namespace gui_detail

using namespace gui_detail;

export class Gui {
public:
    static Gui& Global();
    void Start();
    void Stop();
};

Gui& Gui::Global() {
    static Gui g;
    return g;
}

void Gui::Start() {
    auto& st = State();
    if (st.running.exchange(true)) return;
    st.stop.store(false);
    st.thread = std::thread([&st] { Run(st); st.running.store(false); });
}

void Gui::Stop() {
    auto& st = State();
    st.stop.store(true);
    if (st.thread.joinable()) st.thread.join();
    st.running.store(false);
}