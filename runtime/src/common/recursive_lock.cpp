// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <vector>
#include "common/assert.h"
#include "common/recursive_lock.h"

namespace Common::Detail {

struct RecursiveLockState {
    void* mutex;
    RecursiveLockType type;
    int count;
};

// A thread holds a few of these at most, and takes them thousands of times in a frame.
thread_local std::vector<RecursiveLockState> g_recursive_locks;

bool IncrementRecursiveLock(void* mutex, RecursiveLockType type) {
    const auto it = std::ranges::find(g_recursive_locks, mutex, &RecursiveLockState::mutex);
    if (it == g_recursive_locks.end()) {
        g_recursive_locks.push_back({mutex, type, 1});
        return true;
    }
    ASSERT(it->type == type);
    ++it->count;
    return false;
}

bool DecrementRecursiveLock(void* mutex, RecursiveLockType type) {
    const auto it = std::ranges::find(g_recursive_locks, mutex, &RecursiveLockState::mutex);
    ASSERT(it != g_recursive_locks.end() && it->type == type);
    if (--it->count == 0) {
        *it = g_recursive_locks.back();
        g_recursive_locks.pop_back();
        return true;
    }
    return false;
}

} // namespace Common::Detail
