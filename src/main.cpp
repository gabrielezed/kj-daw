#include "session.hpp"
#include <raylib.h>
#include <cstdlib>
#include <chrono>

namespace fs = std::filesystem;
fs::path chooseFile(void*,bool,bool);
bool replaceFile(const fs::path&,const fs::path&);
bool mayDiscard(void*);

struct Style { Color bg, surface, ink, muted, line, field, accent; };
Style palette(bool dark) {
    if(dark) return {{21,25,32,255},{31,36,45,255},{240,243,248,255},{170,180,197,255},{60,69,84,255},{42,49,61,255},{67,75,190,255}};
    return {{243,245,249,255},WHITE,{32,40,58,255},{83,96,118,255},{214,220,231,255},{236,239,246,255},{68,73,190,255}};
}
constexpr std::array<Color,4> colors{{{109,95,217,255},{218,117,69,255},{40,155,135,255},{193,88,135,255}}};

struct Canvas {
    Font regular, bold;
    Style p;
    Vector2 mouse;
    bool click;
    void label(const char* txt,float x,float y,float size,Color color,bool heavy=false) const {
        DrawTextEx(heavy?bold:regular,txt,{x,y},size,0,color);
    }
    bool over(Rectangle r) const { return CheckCollisionPointRec(mouse,r); }
    bool button(Rectangle r,const char* txt,bool active=false) const {
        DrawRectangleRounded(r,.21f,6,active?p.accent:(over(r)?p.line:p.field));
        Vector2 dim=MeasureTextEx(bold,txt,15,0);
        label(txt,r.x+(r.width-dim.x)/2,r.y+(r.height-15)/2,15,active?WHITE:p.ink,true);
        return click && over(r);
    }
};

int main() {
    const auto pref=fs::path(std::getenv("LOCALAPPDATA")?std::getenv("LOCALAPPDATA"):".")/"KJ"/"theme.txt";
    std::string choice;
    std::ifstream(pref)>>choice;
    bool dark=choice=="dark";
    SetConfigFlags(FLAG_WINDOW_RESIZABLE|FLAG_MSAA_4X_HINT);
    InitWindow(1180,720,"KJ Studio");
    SetWindowMinSize(920,675);
    SetExitKey(KEY_NULL);
    SetTargetFPS(60);
    auto fontDir=fs::path(std::getenv("WINDIR")?std::getenv("WINDIR"):"C:/Windows")/"Fonts";
    Font regular=LoadFontEx((fontDir/"segoeui.ttf").string().c_str(),40,nullptr,0);
    Font bold=LoadFontEx((fontDir/"segoeuib.ttf").string().c_str(),40,nullptr,0);
    SetTextureFilter(regular.texture,TEXTURE_FILTER_BILINEAR);
    SetTextureFilter(bold.texture,TEXTURE_FILTER_BILINEAR);
    const auto kit=kj::synthesize();
    kj::Session session;
    InitAudioDevice();
    SetAudioStreamBufferSizeDefault(1024);
    AudioStream stream{};
    if(IsAudioDeviceReady()) stream=LoadAudioStream(kj::rate,32,1);
    bool device=IsAudioStreamValid(stream);
    bool playing=false,dirty=false;
    int pos=0,bar=0,selected=0,gainDrag=-1;
    fs::path project;
    std::string status=device?"Ready":"Audio output unavailable. WAV export is available.";
    auto stop=[&] { if(device) StopAudioStream(stream); playing=false; pos=0; };
    auto write=[&](bool wave) {
        stop();
        fs::path dest=(!wave && !project.empty())?project:chooseFile(GetWindowHandle(),true,wave);
        if(dest.empty()) return;
        auto temp=dest;
        temp+=L".tmp-"+std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count());
        std::ofstream out(temp,std::ios::binary);
        bool ok=wave?kj::wav(out,session,kit):kj::save(out,session);
        out.close();
        if(!ok || !out || !replaceFile(temp,dest)) {
            std::error_code ec; fs::remove(temp,ec); status="Could not write file."; return;
        }
        if(!wave){project=dest; dirty=false;}
        status=wave?"Exported stereo WAV at 48 kHz.":"Session saved.";
    };
    while(true) {
        if(WindowShouldClose() && (!dirty || mayDiscard(GetWindowHandle()))) break;
        if(playing) {
            std::array<float,1024> block;
            while(IsAudioStreamProcessed(stream)) {
                int filled=0;
                while(filled<int(block.size())) {
                    int n=std::min(int(block.size())-filled,session.length()-pos);
                    kj::render(session,kit,pos,block.data()+filled,n);
                    filled+=n; pos=(pos+n)%session.length();
                }
                UpdateAudioStream(stream,block.data(),block.size());
            }
        }
        const int cursor=session.stepAt((pos+session.length()-2048)%session.length());
        const float w=float(GetScreenWidth()), h=float(GetScreenHeight());
        Canvas ui{regular,bold,palette(dark),GetMousePosition(),IsMouseButtonPressed(MOUSE_BUTTON_LEFT)};
        auto p=ui.p;
        BeginDrawing();
        ClearBackground(p.bg);
        DrawRectangleRec({0,0,w,64},p.surface);
        ui.label("KJ",22,7,40,p.accent,true);
        ui.label("Studio",80,19,21,p.ink,true);
        if(ui.button({w-360,15,70,34},"Open")) {
            stop();
            auto path=chooseFile(GetWindowHandle(),false,false);
            if(!path.empty() && (!dirty || mayDiscard(GetWindowHandle()))) {
                std::ifstream in(path,std::ios::binary);
                if(kj::load(in,session)){project=path;dirty=false;status="Session opened.";}
                else status="Could not read this KJ session.";
            }
        }
        if(ui.button({w-282,15,66,34},"Save") || (IsKeyDown(KEY_LEFT_CONTROL)&&IsKeyPressed(KEY_S))) write(false);
        if(ui.button({w-208,15,104,34},"Export WAV")) write(true);
        if(ui.button({w-96,15,74,34},dark?"Light":"Dark") || IsKeyPressed(KEY_T)) {
            dark=!dark; std::error_code ec; fs::create_directories(pref.parent_path(),ec);
            std::ofstream out(pref); out<<(dark?"dark":"light"); out.close();
            if(!out) status="Could not save appearance preference.";
        }
        ui.label("Arrangement",24,81,29,p.ink,true);
        ui.label(project.empty()?(dirty?"Untitled session *":"Untitled session"): (dirty?"Saved session *":"Saved session"),26,119,15,p.muted);
        if(ui.button({w-350,90,90,38},playing?"Stop":"Play",true) || IsKeyPressed(KEY_SPACE)) {
            if(playing) stop(); else if(device){pos=0; PlayAudioStream(stream); playing=true;}
        }
        if(ui.button({w-241,90,30,38},"-")){session.bpm=std::max(40,session.bpm-1); pos%=session.length();dirty=true;}
        ui.label(TextFormat("%d BPM",session.bpm),w-202,99,17,p.ink,true);
        if(ui.button({w-117,90,30,38},"+")){session.bpm=std::min(240,session.bpm+1);pos%=session.length();dirty=true;}
        ui.label("4/4",w-64,99,17,p.muted);
        float left=162, right=w-26, bw=(right-left)/4;
        DrawRectangleRec({20,151,w-40,230},p.surface);
        ui.label("TRACK",34,165,14,p.muted,true);
        for(int b=0;b<4;++b) {
            float x=left+b*bw;
            ui.label(TextFormat("Bar %d",b+1),x+6,163,15,p.ink,true);
            if(b==bar) DrawRectangleRec({x,185,bw-3,3},p.accent);
        }
        for(int lane=0;lane<kj::lanes;++lane) {
            float y=194+lane*45;
            DrawRectangleRec({30,y+9,4,22},colors[lane]);
            ui.label(kj::names[lane],43,y+8,18,p.ink,true);
            for(int b=0;b<4;++b) {
                Rectangle clip{left+b*bw,y,bw-3,39};
                DrawRectangleRounded(clip,.14,4,b==bar&&lane==selected?p.line:p.field);
                for(int n=0;n<16;++n) {
                    int v=session.tracks[lane].velocity[b*16+n];
                    if(v) DrawRectangleRec({clip.x+4+n*(bw-10)/16,y+33-v*.18f,(bw-10)/16-2,v*.18f},colors[lane]);
                }
                if(ui.click&&ui.over(clip)){bar=b;selected=lane;}
            }
        }
        if(playing) DrawRectangleRec({left+(cursor+.5f)*bw/16,189,2,183},p.ink);
        float editorY=397;
        DrawRectangleRec({20,editorY,w-40,h-editorY-45},p.surface);
        ui.label("Pattern editor",34,editorY+13,23,p.ink,true);
        ui.label(TextFormat("Bar %d",bar+1),204,editorY+19,16,p.accent,true);
        ui.label("Left click: toggle     Right click: accent",right-272,editorY+19,15,p.muted);
        float grid=170, gridEnd=right-156, cell=(gridEnd-grid)/16;
        ui.label("MIX",gridEnd+48,editorY+54,13,p.muted,true);
        for(int n=0;n<16;n+=4) ui.label(TextFormat("%d",n/4+1),grid+cell*n+2,editorY+52,14,p.muted,true);
        if(!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) gainDrag=-1;
        for(int lane=0;lane<4;++lane) {
            auto& track=session.tracks[lane];
            float y=editorY+76+lane*39;
            ui.label(kj::names[lane],35,y+4,17,p.ink,lane==selected);
            if(ui.button({125,y,30,29},"M",track.mute)){track.mute=!track.mute;dirty=true;}
            for(int n=0;n<16;++n) {
                int& v=track.velocity[bar*16+n];
                Rectangle r{grid+n*cell,y,cell-(n%4==3?6.f:3.f),29};
                DrawRectangleRounded(r,.16,4,v?ColorAlpha(colors[lane],track.mute?.35f:.55f+v*.003f):p.field);
                if(v) DrawRectangleRec({r.x+3,y+22,(r.width-6)*v/127,3},WHITE);
                if(playing && cursor==bar*16+n) DrawRectangleRec({r.x,y+31,r.width,2},p.accent);
                if(ui.over(r)){
                    if(ui.click){v=v?0:90;dirty=true;selected=lane;}
                    if(IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)){v=v<65?85:v<100?120:48;dirty=true;selected=lane;}
                }
            }
            float x=gridEnd+10;
            Rectangle slider{x,y,86,29};
            if(ui.over(slider)&&ui.click) gainDrag=lane;
            if(gainDrag==lane){track.gain=std::clamp(int((ui.mouse.x-x)*100/86),0,100);dirty=true;}
            DrawRectangleRec({x,y+13,86,4},p.line);
            DrawRectangleRec({x,y+13,track.gain*.86f,4},colors[lane]);
            DrawCircleV({x+track.gain*.86f,y+15},5,p.ink);
            ui.label(TextFormat("%d%%",track.gain),x+94,y+6,14,p.muted);
        }
        ui.label(status.c_str(),24,h-31,15,p.muted);
        ui.label(playing?TextFormat("Loop   %d.%d",cursor/16+1,cursor%16/4+1):"Stopped",w-105,h-31,15,p.ink,true);
        EndDrawing();
    }
    if(device) UnloadAudioStream(stream);
    CloseAudioDevice(); UnloadFont(regular); UnloadFont(bold); CloseWindow();
}
