// Vox Studio - point d'entrée Windows (Win32 + DirectX 11)
#include "win_audio.h"
#include "ui.h"
#include "updater.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include <d3d11.h>
#include <cstdio>
#include <complex>
#include <functional>
#include <string>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ============================================================ DirectX 11
static ID3D11Device* gDev = nullptr;
static ID3D11DeviceContext* gCtx = nullptr;
static IDXGISwapChain* gSwap = nullptr;
static ID3D11RenderTargetView* gRtv = nullptr;
static UINT gResizeW = 0, gResizeH = 0;

static void createRT() {
    ID3D11Texture2D* back = nullptr;
    gSwap->GetBuffer(0, IID_PPV_ARGS(&back));
    if (back) { gDev->CreateRenderTargetView(back, nullptr, &gRtv); back->Release(); }
}
static void cleanupRT() { if (gRtv) { gRtv->Release(); gRtv = nullptr; } }
static bool createDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60; sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd; sd.SampleDesc.Count = 1; sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL fl;
    const D3D_FEATURE_LEVEL fls[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, fls, 2, D3D11_SDK_VERSION, &sd, &gSwap, &gDev, &fl, &gCtx);
    if (FAILED(hr)) hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, fls, 2, D3D11_SDK_VERSION, &sd, &gSwap, &gDev, &fl, &gCtx);
    if (FAILED(hr)) return false;
    createRT();
    return true;
}
static void cleanupDevice() { cleanupRT(); if (gSwap) gSwap->Release(); if (gCtx) gCtx->Release(); if (gDev) gDev->Release(); }

static LRESULT WINAPI WndProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (ImGui_ImplWin32_WndProcHandler(h, msg, w, l)) return true;
    switch (msg) {
    case WM_SIZE: if (w == SIZE_MINIMIZED) return 0; gResizeW = LOWORD(l); gResizeH = HIWORD(l); return 0;
    case WM_GETMINMAXINFO: { auto* mm = (MINMAXINFO*)l; mm->ptMinTrackSize = {1100, 700}; return 0; }
    case WM_SYSCOMMAND: if ((w & 0xfff0) == SC_KEYMENU) return 0; break;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, w, l);
}

// ============================================================ main
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int) {
    bool afterUpdate = cmdLine && wcsstr(cmdLine, L"--updated");
    HANDLE single = CreateMutexW(nullptr, TRUE, L"VoxStudio.SingleInstance");
    for (int i = 0; afterUpdate && GetLastError() == ERROR_ALREADY_EXISTS && i < 100; ++i) { // l'ancienne version se ferme
        CloseHandle(single); Sleep(100);
        single = CreateMutexW(nullptr, TRUE, L"VoxStudio.SingleInstance");
    }
    Updater::cleanupOld();
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND w = FindWindowW(L"VoxStudioWnd", nullptr);
        if (w) { ShowWindow(w, SW_RESTORE); SetForegroundWindow(w); }
        return 0;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ImGui_ImplWin32_EnableDpiAwareness();

    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, WndProc, 0, 0, hInst, LoadIconW(hInst, MAKEINTRESOURCEW(1)), LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"VoxStudioWnd", nullptr};
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    RegisterClassExW(&wc);
    float dpi = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"Vox Studio", WS_OVERLAPPEDWINDOW, 80, 60, (int)(1400 * dpi), (int)(900 * dpi), nullptr, nullptr, hInst, nullptr);
    // Barre de titre sombre (Windows 10 20H1+ / 11)
    { BOOL dark = TRUE; typedef HRESULT(WINAPI * DwmSet)(HWND, DWORD, LPCVOID, DWORD);
      if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) { if (auto f = (DwmSet)GetProcAddress(dwm, "DwmSetWindowAttribute")) { f(hwnd, 20, &dark, sizeof dark); COLORREF c = RGB(11, 11, 12); f(hwnd, 35, &c, sizeof c); } } }
    if (!createDevice(hwnd)) { cleanupDevice(); UnregisterClassW(wc.lpszClassName, hInst); return 1; }
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    uiSetup(dpi, 1.0f);
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(gDev, gCtx);

    App* app = appCreate();
    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg); DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;
        appTick(app);   // tourne aussi fenêtre réduite (bascule des sorties, relance de la voix)
        if (IsIconic(hwnd)) { Sleep(50); continue; }
        if (gResizeW) { cleanupRT(); gSwap->ResizeBuffers(0, gResizeW, gResizeH, DXGI_FORMAT_UNKNOWN, 0); gResizeW = gResizeH = 0; createRT(); }

        if (appWantsRelaunch(app)) {
            appPrepareExit(app);
            if (single) { CloseHandle(single); single = nullptr; }
            appRelaunch(app);
            ExitProcess(0);   // fermeture immédiate : l'ancienne version ne doit plus rien traiter
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        appDraw(app);
        ImGui::Render();
        const float clear[4] = {0, 0, 0, 1};
        gCtx->OMSetRenderTargets(1, &gRtv, nullptr);
        gCtx->ClearRenderTargetView(gRtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        gSwap->Present(1, 0);
    }

    appDestroy(app);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanupDevice();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, hInst);
    CoUninitialize();
    if (single) CloseHandle(single);
    return 0;
}
