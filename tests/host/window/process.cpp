#include <cstdlib>
#include <windows.h>

#include "host/window/window.hpp"

int main(int argc, char** argv) {
    if (argc != 2) {
        return 1;
    }
    const auto parent = std::strtoull(argv[1], nullptr, 10);
    lichii::host::Window window;
    if (!window.SetSurface({LX_SURFACE_WIN32, 320, 240, 1, parent})) {
        return 2;
    }
    const auto handle = std::get<lichii::host::Win32Surface>(window.Native()).window;
    SetFocus(static_cast<HWND>(handle));
    if (!PostMessageW(reinterpret_cast<HWND>(parent), WM_APP, reinterpret_cast<WPARAM>(handle), 0)) {
        return 3;
    }
    Sleep(30000);
    return 4;
}
