// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>

#include "common/types.h"

#ifdef _WIN64
#include <windows.h>
#else
#include <mutex>
#endif

namespace Libraries::Kernel {

/// On Windows this only calls the system when a thread really has to wait. The game locks thousands
/// of times in a frame, nearly always without a dispute. A thread that wakes up also has to win the
/// lock again: handing it over would stop everyone else until that thread runs.
class TimedMutex {
public:
    TimedMutex();
    ~TimedMutex();

    TimedMutex(const TimedMutex&) = delete;
    TimedMutex& operator=(const TimedMutex&) = delete;

    void lock();
    bool try_lock();

    void unlock();

    template <class Rep, class Period>
    bool try_lock_for(const std::chrono::duration<Rep, Period>& rel_time) {
#ifdef _WIN64
        constexpr auto zero = std::chrono::duration<Rep, Period>::zero();
        const auto now = std::chrono::steady_clock::now();

        std::chrono::steady_clock::time_point abs_time = now;
        if (rel_time > zero) {
            constexpr auto max = (std::chrono::steady_clock::time_point::max)();
            if (abs_time < max - rel_time) {
                abs_time += rel_time;
            } else {
                abs_time = max;
            }
        }

        return try_lock_until(abs_time);
#else
        return mtx.try_lock_for(rel_time);
#endif
    }

    template <class Clock, class Duration>
    bool try_lock_until(const std::chrono::time_point<Clock, Duration>& abs_time) {
#ifdef _WIN64
        if (TryFor(SpinLoops)) {
            return true;
        }
        while (state.exchange(Awaited, std::memory_order_acquire) != Free) {
            const auto now = Clock::now();
            if (abs_time <= now) {
                return false;
            }
            constexpr s64 longest = INFINITE - 1;
            const s64 rel_ms =
                std::chrono::ceil<std::chrono::milliseconds>(abs_time - now).count();
            WaitForSingleObjectEx(released, static_cast<DWORD>(std::min(rel_ms, longest)), true);
        }
        return true;
#else
        return mtx.try_lock_until(abs_time);
#endif
    }

private:
#ifdef _WIN64
    static constexpr int SpinLoops = 200; ///< A few microseconds: less than a trip to the system.

    bool TryFor(int loops);

    enum State : u32 {
        Free,
        Taken,
        Awaited, ///< Taken, and somebody may be waiting for it.
    };
    std::atomic<u32> state{Free};
    HANDLE released; ///< Lets one waiting thread try again.
#else
    std::timed_mutex mtx;
#endif
};

} // namespace Libraries::Kernel
