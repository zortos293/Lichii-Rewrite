#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <thread>
#include <vector>
#include <windows.h>

#include "host/window/window.hpp"

namespace lichii::host {
namespace {

TEST_CASE("Win32 draws on the game HWND and reports native changes") {
    std::vector<WindowEvent> events;
    Window window([&](WindowEvent event) { events.push_back(event); });
    REQUIRE(window.SetSurface({LX_SURFACE_OWN_WINDOW, 320, 240, 1, 0}));
    const auto [instance, handle] = std::get<Win32Surface>(window.Native());
    const auto hwnd = static_cast<HWND>(handle);
    REQUIRE(instance == GetModuleHandleW(nullptr));
    REQUIRE(IsWindowVisible(hwnd));
    REQUIRE(events == std::vector{WindowEvent::SurfaceReplaced});
    window.Poll();
    const auto dc = GetDC(hwnd);
    REQUIRE(dc);
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            const auto brush = CreateSolidBrush(RGB(255 * x, 255 * y, 100));
            RECT rect{x * 160, y * 120, (x + 1) * 160, (y + 1) * 120};
            REQUIRE(FillRect(dc, &rect, brush));
            DeleteObject(brush);
        }
    }
    GdiFlush();
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            CHECK(GetPixel(dc, x * 160 + 80, y * 120 + 60) == RGB(255 * x, 255 * y, 100));
        }
    }
    ReleaseDC(hwnd, dc);
    REQUIRE(window.SetSurface({LX_SURFACE_OWN_WINDOW, 400, 300, 1, 0}));
    REQUIRE(window.State().width == 400);
    REQUIRE(window.State().height == 300);
    REQUIRE(std::ranges::contains(events, WindowEvent::Resized));
    REQUIRE(window.SetFullscreen(true));
    REQUIRE(window.State().fullscreen);
    REQUIRE(window.SetFullscreen(false));
    REQUIRE_FALSE(window.State().fullscreen);
    REQUIRE(std::ranges::count(events, WindowEvent::FullscreenChanged) == 2);
    REQUIRE(PostMessageW(hwnd, WM_CLOSE, 0, 0));
    window.Poll();
    REQUIRE(events.back() == WindowEvent::CloseRequested);
    REQUIRE(IsWindow(hwnd));
    REQUIRE(DestroyWindow(hwnd));
    window.Poll();
    REQUIRE(events.back() == WindowEvent::SurfaceLost);
    REQUIRE(std::holds_alternative<std::monostate>(window.Native()));
    REQUIRE(window.SetSurface({LX_SURFACE_OWN_WINDOW, 320, 240, 1, 0}));
    REQUIRE(events.back() == WindowEvent::SurfaceReplaced);
}

HWND AwaitGame(HANDLE process) {
    const auto start = GetTickCount64();
    while (GetTickCount64() - start < 10000) {
        if (MsgWaitForMultipleObjects(1, &process, false, 100, QS_ALLINPUT) == WAIT_OBJECT_0) {
            break;
        }
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_APP) {
                return reinterpret_cast<HWND>(message.wParam);
            }
            DispatchMessageW(&message);
        }
    }
    return nullptr;
}

void ExerciseFrontend(HWND front) {
    SetFocus(front);
    REQUIRE(SetWindowPos(front, nullptr, 0, 0, 410, 310, SWP_NOZORDER));
    REQUIRE(PostMessageW(front, WM_APP + 1, 0, 0));
    MSG message{};
    REQUIRE(PeekMessageW(&message, front, WM_APP + 1, WM_APP + 1, PM_REMOVE));
    REQUIRE(GetFocus() == front);
}

TEST_CASE("Frontend can regain focus and pump messages with a hung or killed emulator") {
    const HWND front = CreateWindowW(L"STATIC", L"Frontend", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 400, 300,
                                     nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    REQUIRE(front);
    auto command = L"window-process.exe " + std::to_wstring(reinterpret_cast<u64>(front));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    REQUIRE(CreateProcessW(nullptr, command.data(), nullptr, nullptr, false, 0, nullptr, nullptr, &startup,
                           &child));
    CloseHandle(child.hThread);
    const auto game = AwaitGame(child.hProcess);
    REQUIRE(game);
    REQUIRE(GetParent(game) == nullptr);
    REQUIRE(GetWindow(game, GW_OWNER) == nullptr);
    REQUIRE_FALSE(GetWindowLongW(game, GWL_STYLE) & WS_CHILD);
    DWORD pid{};
    GetWindowThreadProcessId(game, &pid);
    REQUIRE(pid == child.dwProcessId);
    REQUIRE_FALSE(SendMessageTimeoutW(game, WM_NULL, 0, 0, SMTO_BLOCK, 100, nullptr));
    std::jthread watchdog([process = child.hProcess] {
        if (WaitForSingleObject(process, 3000) == WAIT_TIMEOUT) {
            TerminateProcess(process, 2);
        }
    });
    ExerciseFrontend(front);
    REQUIRE(WaitForSingleObject(child.hProcess, 0) == WAIT_TIMEOUT);
    REQUIRE(TerminateProcess(child.hProcess, 1));
    REQUIRE(WaitForSingleObject(child.hProcess, 5000) == WAIT_OBJECT_0);
    watchdog.join();
    CloseHandle(child.hProcess);
    REQUIRE_FALSE(IsWindow(game));
    ExerciseFrontend(front);
    DestroyWindow(front);
}

} // namespace
} // namespace lichii::host
