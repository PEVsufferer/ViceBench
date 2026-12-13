// SPDX-License-Identifier: GPL-3.0-or-later
// ViceBenchMockGame: a stand-in D3D12 "game" for the end-to-end test. It plays a fixed script
// (static loading screen -> letterboxed 30 FPS cutscene -> 30 FPS cutscene without HUD -> shader-compile hitches
// with cache writes -> gameplay with HUD -> letterboxed cutscene interruption -> gameplay), drawn with
// ClearRenderTargetView rectangles only, in a window parked off-screen that never takes focus.
// It writes a timeline (phase start times in QPC seconds) so the test can check what ViceBench measured.
#include <windows.h>
#include <shellapi.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {
LARGE_INTEGER g_freq;
double now_s() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / static_cast<double>(g_freq.QuadPart);
}
HANDLE g_timer = nullptr;  // high-resolution waitable timer: plain Sleep() ticks at 15.6 ms and makes presents bunch up
void wait_until(double t) {
    for (;;) {
        const double left = t - now_s();
        if (left <= 0) return;
        if (left > 0.0015 && g_timer) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>((left - 0.001) * 1e7);  // relative, 100 ns units
            SetWaitableTimer(g_timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(g_timer, INFINITE);
        }
    }
}

bool g_quit = false;
LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CLOSE: g_quit = true; DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    }
    return DefWindowProcW(h, m, w, l);
}

std::wstring arg_value(int argc, wchar_t** argv, const wchar_t* name) {
    for (int i = 1; i + 1 < argc; ++i)
        if (!wcscmp(argv[i], name)) return argv[i + 1];
    return {};
}
std::string slurp(const std::wstring& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

constexpr UINT kW = 1280, kH = 720, kBuffers = 2;

struct Renderer {
    ComPtr<ID3D12Device> dev;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> swap;
    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    UINT rtv_size = 0;
    ComPtr<ID3D12Resource> bufs[kBuffers];
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    UINT64 fence_val = 0;
    HANDLE fence_ev = nullptr;

    bool init(HWND hwnd) {
        ComPtr<IDXGIFactory4> fac;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&fac)))) return false;
        if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) {
            ComPtr<IDXGIAdapter> warp;
            if (FAILED(fac->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
                FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))))
                return false;
        }
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return false;
        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = kW;
        sd.Height = kH;
        sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = kBuffers;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGISwapChain1> sc1;
        if (FAILED(fac->CreateSwapChainForHwnd(queue.Get(), hwnd, &sd, nullptr, nullptr, &sc1))) return false;
        fac->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
        sc1.As(&swap);
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.NumDescriptors = kBuffers;
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv_heap)))) return false;
        rtv_size = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        for (UINT i = 0; i < kBuffers; ++i) {
            if (FAILED(swap->GetBuffer(i, IID_PPV_ARGS(&bufs[i])))) return false;
            dev->CreateRenderTargetView(bufs[i].Get(), nullptr, rtv(i));
        }
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
            FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))) ||
            FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))))
            return false;
        list->Close();
        fence_ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        return true;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE rtv(UINT i) const {
        D3D12_CPU_DESCRIPTOR_HANDLE h = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(i) * rtv_size;
        return h;
    }
    void barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        D3D12_RESOURCE_BARRIER br{};
        br.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        br.Transition.pResource = r;
        br.Transition.StateBefore = a;
        br.Transition.StateAfter = b;
        br.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        list->ResourceBarrier(1, &br);
    }

    struct Rect { LONG x0, y0, x1, y1; float r, g, b; };
    void frame(float br, float bg, float bb, const std::vector<Rect>& rects) {
        alloc->Reset();
        list->Reset(alloc.Get(), nullptr);
        const UINT i = swap->GetCurrentBackBufferIndex();
        barrier(bufs[i].Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const float bgc[4] = {br, bg, bb, 1};
        list->ClearRenderTargetView(rtv(i), bgc, 0, nullptr);
        for (const Rect& r : rects) {
            const D3D12_RECT rc{std::max<LONG>(0, r.x0), std::max<LONG>(0, r.y0), std::min<LONG>(kW, r.x1), std::min<LONG>(kH, r.y1)};
            if (rc.right <= rc.left || rc.bottom <= rc.top) continue;
            const float c[4] = {r.r, r.g, r.b, 1};
            list->ClearRenderTargetView(rtv(i), c, 1, &rc);
        }
        barrier(bufs[i].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        list->Close();
        ID3D12CommandList* l[] = {list.Get()};
        queue->ExecuteCommandLists(1, l);
        swap->Present(0, 0);
        queue->Signal(fence.Get(), ++fence_val);
        if (fence->GetCompletedValue() < fence_val) {
            fence->SetEventOnCompletion(fence_val, fence_ev);
            WaitForSingleObject(fence_ev, 2000);
        }
    }
};

// Scene pieces.
void stripes(std::vector<Renderer::Rect>& out, double t, LONG y0, LONG y1) {
    // Diagonal-ish moving blocks; speed is not a multiple of the period, so 4 Hz samples never line up.
    const LONG period = 97, off = static_cast<LONG>(std::fmod(t * 173.0, period));
    for (LONG x = -period + off; x < static_cast<LONG>(kW); x += period)
        out.push_back({x, y0, x + 41, y1, 0.85f, 0.75f, 0.35f});
    const LONG yoff = static_cast<LONG>(std::fmod(t * 61.0, 120.0));
    for (LONG y = y0 - 120 + yoff; y < y1; y += 120)
        out.push_back({0, std::max(y, y0), static_cast<LONG>(kW), std::min(y + 18, y1), 0.2f, 0.45f, 0.8f});
}
void hud(std::vector<Renderer::Rect>& out) {
    out.push_back({16, 16, 196, 136, 0.05f, 0.05f, 0.05f});  // minimap frame
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 5; ++j)
            if ((i + j) % 2) out.push_back({24 + i * 21, 24 + j * 21, 38 + i * 21, 38 + j * 21, 0.95f, 0.95f, 0.95f});
    for (int i = 0; i < 6; ++i)  // ammo / health pips, bottom right
        out.push_back({LONG(kW) - 200 + i * 30, LONG(kH) - 70, LONG(kW) - 182 + i * 30, LONG(kH) - 24, 0.95f, 0.2f, 0.2f});
}
}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    // Off-screen and background windows get power-throttled (timers coalesced) after a while; a benchmark must not be.
    PROCESS_POWER_THROTTLING_STATE pt{PROCESS_POWER_THROTTLING_CURRENT_VERSION,
                                      PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pt, sizeof pt);
    QueryPerformanceFrequency(&g_freq);
    g_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const std::wstring timeline = arg_value(argc, argv, L"--timeline"), settings = arg_value(argc, argv, L"--settings"),
                       profile = arg_value(argc, argv, L"--profile"), cache = arg_value(argc, argv, L"--cache-dir");
    const std::wstring g2 = arg_value(argc, argv, L"--gameplay2");
    const double gameplay2_s = g2.empty() ? 240.0 : _wtof(g2.c_str());
    std::ofstream tl;
    if (!timeline.empty()) tl.open(timeline, std::ios::trunc);
    long presents = 0;
    auto mark = [&](const char* phase) {
        if (tl) tl << phase << ' ' << std::fixed << now_s() << " presents_so_far " << presents << std::endl;
    };

    WNDCLASSW wc{};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.lpszClassName = L"ViceBenchMockGame";
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    RegisterClassW(&wc);
    // Parked right of the whole virtual desktop: nothing appears on screen and it never takes focus.
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 100;
    HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"ViceBench Mock Game", WS_POPUP,
                                x, 0, kW, kH, nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 2;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);

    Renderer r;
    if (!r.init(hwnd)) return 3;

    struct Phase { const char* name; double len, fps; bool bars, hud, moving, spikes; };
    const Phase phases[] = {
        {"loading", 4, 60, false, false, false, false},     {"cutscene_letterbox", 4, 30, true, false, true, false},
        {"cutscene_cap", 3, 30, false, false, true, false}, {"shader_compile", 6, 60, false, true, true, true},
        {"gameplay1", 25, 60, false, true, true, false},    {"cutscene2", 4, 30, true, false, true, false},
        {"gameplay2", gameplay2_s, 60, false, true, true, false}};

    double next = now_s();
    int shader_n = 0;
    double next_spike = 0;
    unsigned rng = 12345;
    for (const Phase& p : phases) {
        mark(p.name);
        const double begin = now_s();
        if (!strcmp(p.name, "gameplay1") && tl) {
            // ViceBench should have the benchmark profile in place, read-only, by the time gameplay starts.
            const DWORD a = settings.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(settings.c_str());
            const bool ro = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY);
            const bool match = !profile.empty() && slurp(settings) == slurp(profile);
            tl << "settings_readonly " << (ro ? 1 : 0) << "\nsettings_profile_match " << (match ? 1 : 0) << std::endl;
        }
        while (!g_quit && now_s() - begin < p.len) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            if (g_quit) break;
            const double t = now_s();
            std::vector<Renderer::Rect> rects;
            if (p.moving) stripes(rects, t, 0, kH);
            else rects.push_back({240, 600, 760, 630, 0.9f, 0.9f, 0.9f});  // frozen progress bar
            if (p.hud) hud(rects);
            if (p.bars) {
                rects.push_back({0, 0, LONG(kW), LONG(kH) * 12 / 100, 0, 0, 0});
                rects.push_back({0, LONG(kH) - LONG(kH) * 12 / 100, LONG(kW), LONG(kH), 0, 0, 0});
            }
            if (p.moving) r.frame(0.35f, 0.4f, 0.3f, rects);
            else r.frame(0.1f, 0.12f, 0.2f, rects);
            ++presents;
            next += 1.0 / p.fps;
            if (p.spikes && t >= next_spike) {
                // A shader compile: a 60-150 ms hitch plus a write to the driver's shader cache.
                rng = rng * 1103515245u + 12345u;
                next += 0.06 + static_cast<double>((rng >> 16) % 91) / 1000.0;
                next_spike = t + 0.6;
                if (!cache.empty()) {
                    std::ofstream f(cache + L"\\shader_" + std::to_wstring(shader_n++) + L".bin", std::ios::binary);
                    f << std::string(64 * 1024, 'x');
                }
            }
            if (now_s() > next + 0.25) next = now_s();  // fell behind (e.g. suspended): don't burst
            wait_until(next);
        }
        if (g_quit) break;
    }
    mark("exit");
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    LocalFree(argv);
    return 0;
}
