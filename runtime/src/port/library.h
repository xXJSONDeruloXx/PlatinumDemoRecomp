// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <utility>

#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_loadso.h>

#include <string>

namespace Port {

/// A library that lies beside the executable and may be missing.
class Library {
public:
    explicit Library(const char* name)
        : handle{SDL_LoadObject((std::string{SDL_GetBasePath()} + name).c_str())} {}
    ~Library() {
        if (handle) {
            SDL_UnloadObject(handle);
        }
    }

    Library(Library&& other) noexcept : handle{std::exchange(other.handle, nullptr)} {}
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    Library& operator=(Library&&) = delete;

    explicit operator bool() const {
        return handle != nullptr;
    }

    template <typename Function>
    Function Get(const char* name) const {
        return reinterpret_cast<Function>(SDL_LoadFunction(handle, name));
    }

private:
    SDL_SharedObject* handle;
};

} // namespace Port
