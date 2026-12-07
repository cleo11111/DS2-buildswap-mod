#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <filesystem>
#include <cstdio>
#include <vector>
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "../core/build_system.hpp"
#include "../ui/build_ui.hpp"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND,UINT,WPARAM,LPARAM);
namespace {
ID3D11Device* device=nullptr;
ID3D11DeviceContext* device_context=nullptr;
IDXGISwapChain* swap_chain=nullptr;
ID3D11RenderTargetView* target=nullptr;
void release_target() { if(target) { target->Release(); target=nullptr; } }
bool make_target() {
    ID3D11Texture2D* texture=nullptr;
    if(FAILED(swap_chain->GetBuffer(0,__uuidof(ID3D11Texture2D),reinterpret_cast<void**>(&texture)))) return false;
    HRESULT result=device->CreateRenderTargetView(texture,nullptr,&target);
    texture->Release();
    return SUCCEEDED(result);
}
LRESULT CALLBACK wndproc(HWND window,UINT message,WPARAM wparam,LPARAM lparam) {
    if(ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(window,message,wparam,lparam)) return 1;
    if(message==WM_SIZE && device && wparam!=SIZE_MINIMIZED) {
        release_target();
        swap_chain->ResizeBuffers(0,LOWORD(lparam),HIWORD(lparam),DXGI_FORMAT_UNKNOWN,0);
        make_target();
        return 0;
    }
    if(message==WM_DESTROY) { PostQuitMessage(0); return 0; }
    if(message==WM_SYSCOMMAND && (wparam&0xfff0)==SC_KEYMENU) return 0;
    return DefWindowProcW(window,message,wparam,lparam);
}
class PreviewAdapter : public ds2build::GameAdapter {
public:
    ds2build::GameSnapshot current;
    ds2build::Context context{true,false,true,true};
    std::vector<ds2build::ui::InventoryItem> inventory;
    ds2build::Result read(ds2build::GameSnapshot& snapshot,ds2build::Context& where) const override {
        snapshot=current; where=context; return {};
    }
    ds2build::Result level_cost(std::uint32_t,std::uint64_t& cost) const override {
        // The standalone UI fixture uses a fixed test price. The game adapter
        // must obtain the real price from the game, never from this fixture.
        cost=1000; return {};
    }
    bool has_item(const ds2build::ItemIdentity& item,std::size_t) const override {
        if(item.empty()) return true;
        for(const auto& owned:inventory) if(owned.identity==item) return owned.available;
        return false;
    }
    ds2build::Result apply(const ds2build::GameSnapshot& before,const ds2build::GameSnapshot& after,std::uint64_t) override {
        if(current!=before) return ds2build::Result::failure(ds2build::Error::AdapterFailure,"Fixture changed before commit");
        current=after; return {};
    }
    ds2build::Result rollback(const ds2build::GameSnapshot& before,const ds2build::GameSnapshot&,std::uint64_t) override {
        current=before; return {};
    }
};
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int) {
    WNDCLASSEXW wc{}; wc.cbSize=sizeof(wc); wc.style=CS_CLASSDC;
    wc.lpfnWndProc=wndproc; wc.hInstance=instance;
    wc.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32512)); wc.lpszClassName=L"BuildSwapPreview";
    if(!RegisterClassExW(&wc)) return 1;
    HWND window=CreateWindowW(wc.lpszClassName,L"BuildSwap — проверка интерфейса",WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,CW_USEDEFAULT,1240,1050,nullptr,nullptr,instance,nullptr);
    if(!window) return 2;
    DXGI_SWAP_CHAIN_DESC desc{}; desc.BufferCount=2;
    desc.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.OutputWindow=window;
    desc.SampleDesc.Count=1; desc.Windowed=TRUE; desc.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL level;
    HRESULT result=D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,
        D3D11_SDK_VERSION,&desc,&swap_chain,&device,&level,&device_context);
    if(FAILED(result)) result=D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,
        D3D11_SDK_VERSION,&desc,&swap_chain,&device,&level,&device_context);
    if(FAILED(result) || !make_target()) return 3;
    IMGUI_CHECKVERSION(); ImGui::CreateContext();
    auto& io=ImGui::GetIO(); io.IniFilename=nullptr;
    io.ConfigFlags|=ImGuiConfigFlags_NavEnableKeyboard;
    ds2build::ui::initialize_style_and_fonts();
    ImGui_ImplWin32_Init(window); ImGui_ImplDX11_Init(device,device_context);
    PreviewAdapter adapter;
    adapter.current.character_id="UI-fixture-only";
    adapter.current.souls=50000; adapter.current.stats={26,16,14,11,16,16,14,11,10};
    adapter.current.soul_level=81;
    using Kind=ds2build::ui::ItemKind;
    adapter.inventory={
        {{1,100001,0,0},Kind::Weapon,"Длинный меч",true,"Мечи"},
        {{2,100002,5,0},Kind::Weapon,"Рапира",true,"Колющие мечи"},
        {{3,100003,3,0},Kind::Weapon,"Посох",true,"Катализаторы"},
        {{4,200001,0,0},Kind::Head,"Шлем рыцаря",true,""},
        {{5,200002,0,0},Kind::Body,"Доспех рыцаря",true,""},
        {{6,200003,0,0},Kind::Arms,"Перчатки рыцаря",true,""},
        {{7,200004,0,0},Kind::Legs,"Поножи рыцаря",true,""},
        {{8,300001,0,0},Kind::Ring,"Кольцо хлоранти",true,""},
        {{9,300002,0,0},Kind::Ring,"Кольцо клинков",true,""}};
    wchar_t own_path[32768]{}; GetModuleFileNameW(nullptr,own_path,32768);
    auto storage=std::filesystem::path(own_path).parent_path()/L"preview-data"/
        std::to_wstring(GetCurrentProcessId())/L"fixture.builds";
    ds2build::Engine engine(adapter,storage);
    auto initialized=engine.initialize({{6,6,6,6,6,6,6,6,6},1});
    ds2build::ui::Menu menu; menu.open(ds2build::ui::Context::Bonfire);
    std::string status=initialized ? "Тест интерфейса: вымышленные предметы и цена. Игра не подключена." : initialized.detail;
    bool status_error=!initialized;
    ShowWindow(window,SW_SHOW); UpdateWindow(window);
    bool running=true;
    while(running) {
        MSG message;
        while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) {
            TranslateMessage(&message); DispatchMessageW(&message);
            if(message.message==WM_QUIT) running=false;
        }
        if(!running) break;
        ImGui_ImplDX11_NewFrame(); ImGui_ImplWin32_NewFrame(); ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(12,12),ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x-24,95),ImGuiCond_Always);
        ImGui::Begin("UI fixture context",nullptr,ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoResize|ImGuiWindowFlags_NoMove);
        ImGui::TextUnformatted("Проверка интерфейса — отдельное окно, данные вымышленные; память игры не изменяется.");
        if(ImGui::Button("Костёр")) { adapter.context={true,false,true,true}; menu.open(ds2build::ui::Context::Bonfire); }
        ImGui::SameLine();
        if(ImGui::Button("Вестница")) { adapter.context={false,true,true,true}; menu.open(ds2build::ui::Context::Herald); }
        ImGui::SameLine();
        if(ImGui::Button("Вне меню")) { adapter.context={false,false,true,true}; }
        ImGui::SameLine();
        if(ImGui::Button("Открыть просмотр")) menu.open(ds2build::ui::Context::None);
        ImGui::End();
        ds2build::ui::Snapshot view;
        view.state=engine.state(); view.inventory=adapter.inventory;
        view.initialized=engine.initialized();
        view.context=adapter.context.at_bonfire ? ds2build::ui::Context::Bonfire :
            adapter.context.at_herald ? ds2build::ui::Context::Herald : ds2build::ui::Context::None;
        view.can_edit_gear=adapter.context.at_bonfire; view.can_buy_level=adapter.context.at_bonfire;
        view.can_edit_stats=adapter.context.at_herald; view.can_activate=true;
        view.price_known=true; view.souls=adapter.current.souls; view.next_level_cost=1000;
        view.status=status; view.status_is_error=status_error;
        menu.render(view,[&](const ds2build::ui::Action& action) {
            ds2build::Result outcome;
            using Action=ds2build::ui::ActionKind;
            switch(action.kind) {
                case Action::SavePreset: outcome=engine.save_preset(action.preset,action.name,action.equipment); break;
                case Action::BuyLevel: outcome=engine.buy_level(); break;
                case Action::ReplaceAllocation: outcome=engine.replace_allocation(action.preset,action.allocated); break;
                case Action::Activate: outcome=engine.activate(action.preset); break;
                case Action::Close: menu.close(); return;
            }
            status_error=!outcome;
            status=outcome ? "Операция выполнена в тестовых данных." : ds2build::ui::error_message(outcome.error);
            if(!outcome && !outcome.detail.empty()) status+=" "+outcome.detail;
        });
        ImGui::Render();
        const float background[]={0.025f,0.027f,0.033f,1.0f};
        device_context->OMSetRenderTargets(1,&target,nullptr);
        device_context->ClearRenderTargetView(target,background);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        swap_chain->Present(1,0);
    }
    ImGui_ImplDX11_Shutdown(); ImGui_ImplWin32_Shutdown(); ImGui::DestroyContext();
    release_target(); swap_chain->Release(); device_context->Release(); device->Release();
    DestroyWindow(window); UnregisterClassW(wc.lpszClassName,instance);
    return 0;
}
