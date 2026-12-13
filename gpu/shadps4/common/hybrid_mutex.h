// SPDX-License-Identifier: GPL-2.0-or-later
// gport: the lock the buffer cache and the page manager use where glibc's adaptive mutex
// (PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP) is missing, i.e. on Android's Bionic. The upstream
// fallback there is Common::SpinLock, which never sleeps: on a phone, where the game's guest
// threads, the GPU threads and FEXCore share a few big cores, a waiter spins through whole time
// slices whenever the holder is preempted (CPU time, heat, stutter). This spins briefly, as the
// adaptive mutex does, and then blocks in the kernel.
#pragma once

#include <mutex>

namespace Common {

class HybridMutex {
public:
    void lock() {
        for (int spin = 0; spin < SpinCount; ++spin) {
            if (mutex.try_lock()) {
                return;
            }
#if defined(__aarch64__)
            asm volatile("yield");
#elif defined(__x86_64__)
            __builtin_ia32_pause();
#endif
        }
        mutex.lock();
    }
    void unlock() {
        mutex.unlock();
    }
    [[nodiscard]] bool try_lock() {
        return mutex.try_lock();
    }

private:
    static constexpr int SpinCount = 100; ///< about glibc's adaptive mutex default
    std::mutex mutex;
};

} // namespace Common
