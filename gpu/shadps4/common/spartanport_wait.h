// SPDX-FileCopyrightText: Copyright 2026 SpartanPort
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <climits>
#include <cstdint>
#ifdef __linux__
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace Common {

/// spartanport: waiting for another thread without burning a core. A short spin, then the kernel
/// (futex) until the other side calls Wake(). Replaces "yield until done" loops, which on Android
/// kept a fast core busy for the whole wait (profiled on the S25 Ultra).
class SleepingWait {
public:
    /// Waits until `done()` is true.
    template <typename Done>
    void Wait(Done&& done) {
        for (unsigned spins = 0; spins < 4096; ++spins) {
            if (done()) {
                return;
            }
            Relax();
        }
        // A count, not a flag: several threads may wait at once, and one leaving must not hide
        // the others from Wake().
        waiters.fetch_add(1, std::memory_order_seq_cst);
        while (true) {
            const std::uint32_t seen = word.load(std::memory_order_seq_cst);
            if (done()) {
                break;
            }
#ifdef __linux__
            syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&word), FUTEX_WAIT_PRIVATE, seen,
                    nullptr, nullptr, 0);
#else
            word.wait(seen, std::memory_order_seq_cst);
#endif
        }
        waiters.fetch_sub(1, std::memory_order_relaxed);
    }

    /// After making `done()` true: wakes a waiter, if there is one (cheap otherwise).
    void Wake() noexcept {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (waiters.load(std::memory_order_relaxed) == 0) {
            return;
        }
        word.fetch_add(1, std::memory_order_seq_cst);
#ifdef __linux__
        syscall(SYS_futex, reinterpret_cast<std::uint32_t*>(&word), FUTEX_WAKE_PRIVATE, INT_MAX,
                nullptr, nullptr, 0);
#else
        word.notify_all();
#endif
    }

private:
    static void Relax() noexcept {
#if defined(__aarch64__)
        __asm__ volatile("yield");
#elif defined(__x86_64__) || defined(_M_X64)
        __builtin_ia32_pause();
#endif
    }

    std::atomic<std::uint32_t> word{0};
    std::atomic<std::uint32_t> waiters{0};
};

} // namespace Common
