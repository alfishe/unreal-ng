#pragma once

// Run-time loading of the NVIDIA driver libraries (no link-time dependency: a machine without the driver runs the
// rest of the recorder). Windows: nvEncodeAPI64.dll; Linux: libnvidia-encode.so.1 and libcuda.so.1.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <cstring>

namespace nvenclib
{
using Handle = void*;

/// The NVENC API library of this platform, or nullptr
inline Handle OpenEncodeApi()
{
#ifdef _WIN32
    HMODULE module = LoadLibraryA("nvEncodeAPI64.dll");
    if (!module)
        module = LoadLibraryA("nvEncodeAPI.dll");
    return reinterpret_cast<Handle>(module);
#elif defined(__linux__)
    return dlopen("libnvidia-encode.so.1", RTLD_NOW | RTLD_LOCAL);
#else
    return nullptr;
#endif
}

/// The CUDA driver library (Linux), or nullptr
inline Handle OpenCuda()
{
#if defined(__linux__)
    return dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
#else
    return nullptr;
#endif
}

inline void Close(Handle handle)
{
    if (!handle)
        return;
#ifdef _WIN32
    FreeLibrary(reinterpret_cast<HMODULE>(handle));
#else
    dlclose(handle);
#endif
}

/// The symbol as a function pointer of type T, or nullptr
template <typename T>
T Symbol(Handle handle, const char* name)
{
    if (!handle)
        return nullptr;
#ifdef _WIN32
    FARPROC address = GetProcAddress(reinterpret_cast<HMODULE>(handle), name);
#else
    void* address = dlsym(handle, name);
#endif
    // A function pointer of the same size, copied bit for bit: no object-to-function cast for compilers to warn on
    static_assert(sizeof(T) == sizeof(address), "function pointers are pointer-sized");
    T function = nullptr;
    std::memcpy(&function, &address, sizeof(function));
    return function;
}
}  // namespace nvenclib
