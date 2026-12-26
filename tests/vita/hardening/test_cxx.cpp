// What VitaSDK's libstdc++ asks of the library through gthr-posix.h.
#include "hardening.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

thread_local int pte_tls_word = 5;
thread_local char pte_tls_array[64];

int test_thread_local()
{
    pte_tls_word = 100;
    pte_tls_array[63] = 1;
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;

    for (int index = 0; index < 3; ++index)
        threads.emplace_back([&failures, index] {
            if (pte_tls_word != 5 || pte_tls_array[63] != 0)
                ++failures;
            for (int step = 0; step < 200; ++step) {
                pte_tls_word = index * 1000 + step;
                pte_tls_array[63] = static_cast<char>(index);
                pte_sleep_us(10);
                if (pte_tls_word != index * 1000 + step ||
                    pte_tls_array[63] != static_cast<char>(index))
                    ++failures;
            }
        });
    for (auto &thread : threads)
        thread.join();
    PTE_CHECK_EQ(failures.load(), 0);
    PTE_CHECK_EQ(pte_tls_word, 100);
    PTE_CHECK_EQ(pte_tls_array[63], 1);
    pte_tls_word = 5;
    pte_tls_array[63] = 0;
    return 0;
}

std::atomic<int> pte_live_objects_tls{0};
std::atomic<int> pte_bad_peers{0};

struct Tracked {
    std::string text = "a string long enough to need the heap";
    Tracked() { ++pte_live_objects_tls; }
    ~Tracked() { --pte_live_objects_tls; }
};

thread_local Tracked pte_peer;

struct Observer {
    int seen = 0;
    ~Observer()
    {
        // Destroyed before pte_peer, which must still be this thread's object.
        if (pte_peer.text != "changed by its own thread")
            ++pte_bad_peers;
    }
};

thread_local Observer pte_observer;

int test_thread_local_destructors()
{
    std::size_t heap = 0;

    for (int cycle = 0; cycle < 600; ++cycle) {
        if (cycle == 300)
            heap = pte_heap_used();
        std::thread([] {
            pte_peer.text = "changed by its own thread";
            pte_observer.seen = 1;
        }).join();
        PTE_CHECK_EQ(pte_live_objects_tls.load(), 0);
    }
    PTE_CHECK_EQ(pte_bad_peers.load(), 0);
    PTE_CHECK_RANGE(static_cast<int>(pte_heap_used() - heap), -65536, 1024);
    return 0;
}

int test_call_once()
{
    for (int round = 0; round < 200; ++round) {
        std::once_flag flag;
        std::atomic<int> attempts{0};
        std::atomic<int> caught{0};
        std::atomic<int> completed{0};
        std::vector<std::thread> threads;

        for (int index = 0; index < 4; ++index)
            threads.emplace_back([&] {
                for (;;) {
                    try {
                        std::call_once(flag, [&] {
                            if (attempts.fetch_add(1) < 2)
                                throw std::runtime_error("retry");
                            ++completed;
                        });
                        return;
                    } catch (const std::runtime_error &) {
                        ++caught;
                    }
                }
            });
        for (auto &thread : threads)
            thread.join();
        PTE_CHECK_EQ(caught.load(), 2);
        PTE_CHECK_EQ(completed.load(), 1);
        PTE_CHECK_EQ(attempts.load(), 3);
    }
    return 0;
}

void pte_throwing_routine()
{
    throw 42;
}

// An exception that leaves pthread_once must also unwind the library's own
// cleanup record, or the thread's exit later runs a dangling handler.
int test_once_exception_cleanup()
{
    std::thread([] {
        pthread_once_t once = PTHREAD_ONCE_INIT;

        for (int index = 0; index < 3; ++index) {
            try {
                (void)pthread_once(&once, pte_throwing_routine);
            } catch (int) {
            }
        }
        pthread_exit(nullptr);
    }).join();
    return 0;
}

int test_wait_until()
{
    using namespace std::chrono;
    std::mutex mutex;
    std::condition_variable cond;
    std::unique_lock<std::mutex> lock(mutex);

    auto started = pte_now_us();
    PTE_CHECK_TRUE(cond.wait_until(lock, system_clock::now() + 50ms) ==
                   std::cv_status::timeout);
    PTE_CHECK_RANGE(pte_now_us() - started, 48000, 90000);
    started = pte_now_us();
    PTE_CHECK_TRUE(cond.wait_until(lock, steady_clock::now() + 50ms) ==
                   std::cv_status::timeout);
    PTE_CHECK_RANGE(pte_now_us() - started, 48000, 90000);
    started = pte_now_us();
    PTE_CHECK_TRUE(cond.wait_for(lock, -1s) == std::cv_status::timeout);
    PTE_CHECK_RANGE(pte_now_us() - started, 0, 20000);

    bool ready = false;
    std::thread signaler([&] {
        pte_sleep_us(50000);
        std::lock_guard<std::mutex> guard(mutex);
        ready = true;
        cond.notify_one();
    });
    started = pte_now_us();
    PTE_CHECK_TRUE(cond.wait_for(lock, hours(2), [&] { return ready; }));
    PTE_CHECK_RANGE(pte_now_us() - started, 40000, 120000);
    lock.unlock();
    signaler.join();

    std::timed_mutex timed;
    PTE_CHECK_TRUE(timed.try_lock_for(1ms));
    std::thread([&timed] {
        if (timed.try_lock_for(20ms))
            ++pte_bad_peers;
    }).join();
    timed.unlock();
    PTE_CHECK_EQ(pte_bad_peers.load(), 0);
    return 0;
}

int test_concurrency()
{
    // Zero means "unknown", which is what newlib's sysconf leads to: it has no
    // _SC_NPROCESSORS_ONLN.  The library cannot change that answer.
    unsigned int count = std::thread::hardware_concurrency();
    pte_log("  hardware_concurrency() is %u\n", count);
    PTE_CHECK_RANGE(count, 0, 4);
    PTE_CHECK_EQ(pthread_num_processors_np(), 3);
    PTE_CHECK_TRUE(std::this_thread::get_id() != std::thread::id());
    return 0;
}

int test_async()
{
    for (int round = 0; round < 300; ++round) {
        auto first = std::async(std::launch::async, [round] { return round; });
        auto second = std::async(std::launch::async, []() -> int {
            throw std::logic_error("expected");
        });
        std::promise<int> promise;
        auto third = promise.get_future();
        std::thread([&promise, round] {
            promise.set_value_at_thread_exit(round + 1);
        }).join();
        PTE_CHECK_EQ(first.get(), round);
        PTE_CHECK_EQ(third.get(), round + 1);
        bool thrown = false;
        try {
            (void)second.get();
        } catch (const std::logic_error &) {
            thrown = true;
        }
        PTE_CHECK_TRUE(thrown);
    }
    return 0;
}

// std::mutex and std::shared_mutex are constexpr-constructed from the static
// initializers and have trivial destructors, so nothing ever destroys them.
template <typename Mutex>
int churn_mutex(int cycles)
{
    /* What the first call sets up stays. */
    (void)pthread_self();
    int baseline = pte_kernel_objects();
    std::size_t heap = 0;

    for (int cycle = 0; cycle < cycles; ++cycle) {
        if (cycle == 100)
            heap = pte_heap_used();
        Mutex mutex;
        try {
            std::lock_guard<Mutex> guard(mutex);
        } catch (const std::system_error &error) {
            pte_log("  lock failed at cycle %d: %d\n", cycle,
                    error.code().value());
            return 1;
        }
    }
    pte_log("  %d objects left behind, %d heap bytes\n",
            pte_kernel_objects() - baseline,
            static_cast<int>(pte_heap_used() - heap));
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    PTE_CHECK_RANGE(static_cast<int>(pte_heap_used() - heap), -65536, 256);
    return 0;
}

int test_mutex_churn()
{
    return churn_mutex<std::mutex>(20000);
}

int test_shared_mutex_churn()
{
    return churn_mutex<std::shared_mutex>(20000);
}

int test_recursive_mutex_churn()
{
    return churn_mutex<std::recursive_mutex>(20000);
}

// Contention must not leave anything behind either.
int test_contended_mutex_churn()
{
    /* What the first call sets up stays. */
    (void)pthread_self();
    int baseline = pte_kernel_objects();
    std::size_t heap = 0;

    for (int cycle = 0; cycle < 300; ++cycle) {
        if (cycle == 100)
            heap = pte_heap_used();
        std::mutex mutex;
        std::shared_mutex shared;
        int plain = 0;
        std::vector<std::thread> threads;

        for (int index = 0; index < 3; ++index)
            threads.emplace_back([&, index] {
                (void)pte_pin_self(index);
                for (int step = 0; step < 50; ++step) {
                    {
                        std::lock_guard<std::mutex> guard(mutex);
                        ++plain;
                    }
                    if (step % 4 == index) {
                        std::unique_lock<std::shared_mutex> guard(shared);
                        ++plain;
                        --plain;
                    } else {
                        std::shared_lock<std::shared_mutex> guard(shared);
                    }
                }
            });
        for (auto &thread : threads)
            thread.join();
        (void)plain;
    }
    pte_log("  %d objects left behind, %d heap bytes\n",
            pte_kernel_objects() - baseline,
            static_cast<int>(pte_heap_used() - heap));
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    PTE_CHECK_RANGE(static_cast<int>(pte_heap_used() - heap), -65536, 1024);
    return 0;
}

}  // namespace

extern "C" const struct pte_case pte_cxx_cases[] = {
    {"cxx_thread_local", test_thread_local, 20U},
    {"cxx_thread_local_destructors", test_thread_local_destructors, 60U},
    {"cxx_call_once", test_call_once, 30U},
    {"cxx_once_exception_cleanup", test_once_exception_cleanup, 10U},
    {"cxx_wait_until", test_wait_until, 20U},
    {"cxx_hardware_concurrency", test_concurrency, 10U},
    {"cxx_async", test_async, 60U},
    {"cxx_mutex_churn", test_mutex_churn, 60U},
    {"cxx_shared_mutex_churn", test_shared_mutex_churn, 60U},
    {"cxx_recursive_mutex_churn", test_recursive_mutex_churn, 60U},
    {"cxx_contended_churn", test_contended_mutex_churn, 60U},
    {nullptr, nullptr, 0U},
};
