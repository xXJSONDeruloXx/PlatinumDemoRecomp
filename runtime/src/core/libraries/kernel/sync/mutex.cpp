// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "mutex.h"

#include "common/assert.h"

namespace Libraries::Kernel {

#ifdef _WIN64

TimedMutex::TimedMutex() : released{CreateEvent(nullptr, false, false, nullptr)} {
    ASSERT(released);
}

TimedMutex::~TimedMutex() {
    CloseHandle(released);
}

bool TimedMutex::TryFor(int loops) {
    for (;; --loops) {
        u32 expected = Free;
        if (state.load(std::memory_order_relaxed) == Free &&
            state.compare_exchange_strong(expected, Taken, std::memory_order_acquire)) {
            return true;
        }
        if (loops == 0) {
            return false;
        }
        YieldProcessor();
    }
}

void TimedMutex::lock() {
    if (TryFor(SpinLoops)) {
        return;
    }
    while (state.exchange(Awaited, std::memory_order_acquire) != Free) {
        // Alertable: signals of the game arrive in waiting threads.
        WaitForSingleObjectEx(released, INFINITE, true);
    }
}

bool TimedMutex::try_lock() {
    return TryFor(0);
}

void TimedMutex::unlock() {
    // Once it is free, another thread may take it, give it back and destroy it.
    const HANDLE event = released;
    if (state.exchange(Free, std::memory_order_release) == Awaited) {
        SetEvent(event);
    }
}

#else

TimedMutex::TimedMutex() = default;
TimedMutex::~TimedMutex() = default;

void TimedMutex::lock() {
    mtx.lock();
}

bool TimedMutex::try_lock() {
    return mtx.try_lock();
}

void TimedMutex::unlock() {
    mtx.unlock();
}

#endif

} // namespace Libraries::Kernel
