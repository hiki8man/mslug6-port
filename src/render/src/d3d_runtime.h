#pragma once

#include <bit>
#include <string>

#include <windows.h>

namespace dream::render {

// Resolve actual driver exports. Compatibility libraries can supply their own
// D3D symbols even if the OS has no corresponding DLL or 9Ex entry point.
class D3dRuntime {
public:
    explicit D3dRuntime(const wchar_t* dll) {
        wchar_t path[MAX_PATH];
        const auto length = GetSystemDirectoryW(path, MAX_PATH);
        if (length && length < MAX_PATH)
            module_ = LoadLibraryW((std::wstring(path, length) + L"\\" + dll).c_str());
    }

    ~D3dRuntime() {
        if (module_)
            FreeLibrary(module_);
    }
    D3dRuntime(const D3dRuntime&) = delete;
    D3dRuntime& operator=(const D3dRuntime&) = delete;

    template <class Fn>
    Fn find(const char* name) const noexcept {
        return module_ ? std::bit_cast<Fn>(GetProcAddress(module_, name)) : nullptr;
    }

private:
    HMODULE module_ = nullptr;
};

}  // namespace dream::render
