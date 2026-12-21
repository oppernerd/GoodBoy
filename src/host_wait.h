#pragma once

#include <chrono>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

// Host-only waits. Neither a frame wait nor a BGB packet-service slice
// advances any Game Boy clock. Keep all deadlines in steady_clock time.
namespace host_wait
{
    using clock = std::chrono::steady_clock;
    using time_point = clock::time_point;
    using nanoseconds = std::chrono::nanoseconds;
    using microseconds = std::chrono::microseconds;

    class sleep_backend
    {
    public:
#ifdef _WIN32
        sleep_backend()
        {
            // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION (Windows 10 1803+).
            // Use the documented value also with older Windows SDK headers.
            timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002,
                TIMER_MODIFY_STATE | SYNCHRONIZE);
        }
        ~sleep_backend() { close_timer(); }
#else
        sleep_backend() = default;
#endif
        sleep_backend(const sleep_backend&) = delete;
        sleep_backend& operator=(const sleep_backend&) = delete;

        bool allows_short_margin() const
        {
#ifdef _WIN32
            // On unsupported Windows versions keep the known 2 ms margin.
            return timer_ != nullptr;
#else
            return true;
#endif
        }

        void until(time_point deadline)
        {
            for (;;)
            {
                const auto now = clock::now();
                if (now >= deadline) return;
#ifdef _WIN32
                if (timer_)
                {
                    const auto ns = std::chrono::duration_cast<nanoseconds>(deadline - now).count();
                    // Negative is a relative wait, independent of system time.
                    // Round up to the API's 100 ns units (at least one unit).
                    LARGE_INTEGER due;
                    due.QuadPart = -(ns / 100 + 1);
                    if (SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) &&
                        WaitForSingleObject(timer_, INFINITE) == WAIT_OBJECT_0)
                        continue; // Confirm the monotonic deadline was reached.
                    // Unsupported timer or a failed arm/wait: fall back, once.
                    close_timer();
                }
#endif
                std::this_thread::sleep_until(deadline);
            }
        }

    private:
#ifdef _WIN32
        HANDLE timer_ = nullptr;
        void close_timer()
        {
            if (timer_) CloseHandle(timer_);
            timer_ = nullptr;
        }
#endif
    };

    inline sleep_backend& shared_backend()
    {
        // One reusable timer per waiting thread, shared by frame and link waits.
        static thread_local sleep_backend backend;
        return backend;
    }

    inline void sleep_until(time_point deadline)
    {
        if (clock::now() < deadline) shared_backend().until(deadline);
    }

    // Learn the observed overshoot of the blocking wait, not emulation speed.
    // Increase quickly after a late wake and decay slowly during quiet periods.
    // Never reserve more CPU than the former fixed two-millisecond tail.
    class adaptive_margin
    {
    public:
        nanoseconds value() const { return margin_; }
        void observe(nanoseconds lateness)
        {
            const nanoseconds minimum = microseconds(50);
            const nanoseconds maximum = microseconds(2000);
            if (lateness < nanoseconds::zero()) lateness = nanoseconds::zero();
            // Clamp before adding the guard, including very long interruptions.
            const auto wanted = lateness >= maximum - minimum ? maximum : lateness + minimum;
            if (wanted > margin_)
                margin_ = wanted;
            else
                margin_ -= (margin_ - wanted) / 8;
        }
    private:
        nanoseconds margin_ = microseconds(200);
    };

    // Service is optional host work, e.g. nonblocking BGB packet polling
    // while we would otherwise sleep. Do not extend the frame deadline.
    template<typename Service>
    inline void wait_until(time_point deadline, adaptive_margin& margin, Service service)
    {
        if (clock::now() >= deadline) return;
        auto& backend = shared_backend();
        const auto wake = deadline - (backend.allows_short_margin() ?
            margin.value() : nanoseconds(microseconds(2000)));
        if (clock::now() < wake)
        {
            service(wake);
            sleep_until(wake);
            if (backend.allows_short_margin())
                margin.observe(std::chrono::duration_cast<nanoseconds>(clock::now() - wake));
        }
        while (clock::now() < deadline)
            std::this_thread::yield();
    }
}
