/*
 * Enough of GoogleTest, libbase, and Bionic's own test helpers to build
 * Bionic's thread tests against this library.
 */
#ifndef PTE_SHIM_BIONIC_TESTS_H
#define PTE_SHIM_BIONIC_TESTS_H

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <functional>
#include <future>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
/* GCC rejects Bionic's declaration because it knows this function itself. */
#define __emutls_get_address pte_test_emutls_get_address
#else
/* From here on, pthread calls go to the library under test.  The headers
 * above were included first and keep the system's types. */
#define _Noreturn [[noreturn]]
extern "C" {
#include "redirect.h"
}
#define __emutls_get_address vemutls_get_address
/* The system would describe its own limits, not the library's. */
#undef sysconf
static inline long pte_shim_sysconf(int name) {
  return name == _SC_THREAD_KEYS_MAX  ? PTHREAD_KEYS_MAX
         : name == _SC_SEM_VALUE_MAX ? SEM_VALUE_MAX
                                     : -1;
}
#define sysconf pte_shim_sysconf
#endif

namespace testing {

class Test {
 public:
  virtual ~Test() = default;
  virtual void SetUp() {}
  virtual void TearDown() {}
  virtual void TestBody() = 0;
};

namespace internal {

void Register(const char* suite, const char* name, Test* (*create)());
void Fail(const char* file, int line, const std::string& message);
void Skip(const std::string& message);

template <typename T>
std::string Print(const T& value) {
  std::ostringstream stream;
  if constexpr (std::is_same_v<T, std::nullptr_t>) {
    stream << "nullptr";
  } else if constexpr (std::is_convertible_v<const T&, std::string>) {
    stream << '"' << std::string(value) << '"';
  } else if constexpr (std::is_convertible_v<const T&, long long>) {
    stream << static_cast<long long>(value);
  } else if constexpr (std::is_pointer_v<T>) {
    stream << reinterpret_cast<const void*>(value);
  } else {
    stream << "(value)";
  }
  return stream.str();
}

struct Result {
  bool passed;
  std::string text;
  explicit operator bool() const { return passed; }
};

template <typename A, typename B, typename Compare>
Result CompareValues(const A& a, const B& b, const char* text, Compare compare) {
  // NULL arrives here as an integer.
  if constexpr (std::is_integral_v<A> && std::is_pointer_v<B>) {
    return CompareValues(reinterpret_cast<const void*>(static_cast<intptr_t>(a)),
                         static_cast<const void*>(b), text, compare);
  } else if constexpr (std::is_pointer_v<A> && std::is_integral_v<B>) {
    return CompareValues(b, a, text, compare);
  } else {
    if (compare(a, b)) return {true, {}};
  }
  return {false, std::string(text) + ": " + Print(a) + " vs " + Print(b)};
}

class Message {
 public:
  template <typename T>
  Message& operator<<(const T& value) {
    stream_ << value;
    return *this;
  }
  std::string text() const { return stream_.str(); }

 private:
  std::ostringstream stream_;
};

/* Assignment, so that "return Reporter(...) = Message() << ..." is void. */
class Reporter {
 public:
  Reporter(const char* file, int line, std::string text)
      : file_(file), line_(line), text_(std::move(text)) {}
  void operator=(const Message& message) const {
    if (file_ == nullptr)
      Skip(message.text());
    else
      Fail(file_, line_, text_ + " " + message.text());
  }

 private:
  const char* file_;
  int line_;
  std::string text_;
};

}  // namespace internal
}  // namespace testing

/* The names are pasted and quoted right here, before redirect.h can rename a
 * test that is called like the function it tests. */
#define PTE_GTEST(type, suite, name, base)                                    \
  class type : public base {                                                  \
    void TestBody() override;                                                 \
  };                                                                          \
  [[maybe_unused]] static const bool type##_registered =                      \
      (::testing::internal::Register(                                         \
           suite, name, []() -> ::testing::Test* { return new type; }),       \
       true);                                                                 \
  void type::TestBody()
#define TEST(suite, name)                                                     \
  PTE_GTEST(suite##_##name##_Test, #suite, #name, ::testing::Test)
#define TEST_F(fixture, name)                                                 \
  PTE_GTEST(fixture##_##name##_Test, #fixture, #name, fixture)

#define PTE_GTEST_REPORT(result, action)                                      \
  switch (0)                                                                  \
  case 0:                                                                     \
  default:                                                                    \
    if (const ::testing::internal::Result pte_result = (result))              \
      ;                                                                       \
    else                                                                      \
      action ::testing::internal::Reporter(__FILE__, __LINE__,                \
                                           pte_result.text) =                 \
          ::testing::internal::Message()
#define PTE_GTEST_COMPARE(a, b, operation, action)                            \
  PTE_GTEST_REPORT(                                                           \
      ::testing::internal::CompareValues(                                     \
          a, b, #a " " #operation " " #b,                                     \
          [](const auto& x, const auto& y) { return x operation y; }),        \
      action)
#define PTE_GTEST_BOOL(value, expected, action)                               \
  PTE_GTEST_REPORT((::testing::internal::Result{                              \
                       static_cast<bool>(value) == (expected), #value}),      \
                   action)

#define ASSERT_EQ(a, b) PTE_GTEST_COMPARE(a, b, ==, return)
#define ASSERT_NE(a, b) PTE_GTEST_COMPARE(a, b, !=, return)
#define ASSERT_GE(a, b) PTE_GTEST_COMPARE(a, b, >=, return)
#define ASSERT_GT(a, b) PTE_GTEST_COMPARE(a, b, >, return)
#define ASSERT_LE(a, b) PTE_GTEST_COMPARE(a, b, <=, return)
#define ASSERT_LT(a, b) PTE_GTEST_COMPARE(a, b, <, return)
#define ASSERT_TRUE(value) PTE_GTEST_BOOL(value, true, return)
#define ASSERT_FALSE(value) PTE_GTEST_BOOL(value, false, return)
#define ASSERT_STREQ(a, b) ASSERT_EQ(std::string(a), std::string(b))
#define ASSERT_ERRNO(expected) ASSERT_EQ(expected, errno)
#define EXPECT_EQ(a, b) PTE_GTEST_COMPARE(a, b, ==, )
#define EXPECT_TRUE(value) PTE_GTEST_BOOL(value, true, )
#define EXPECT_FALSE(value) PTE_GTEST_BOOL(value, false, )
#define ASSERT_ERRNO_FAILURE(call) ASSERT_EQ(-1, call)
#define GTEST_SKIP()                                                          \
  return ::testing::internal::Reporter(nullptr, 0, std::string()) =           \
             ::testing::internal::Message()

using SilentDeathTest = ::testing::Test;

#define DISALLOW_COPY_AND_ASSIGN(type)                                        \
  type(const type&) = delete;                                                 \
  void operator=(const type&) = delete

namespace android {
namespace base {
template <typename F>
class ScopeGuard {
 public:
  explicit ScopeGuard(F f) : f_(std::move(f)) {}
  ~ScopeGuard() { f_(); }

 private:
  F f_;
};
template <typename F>
ScopeGuard<F> make_scope_guard(F f) {
  return ScopeGuard<F>(std::move(f));
}
}  // namespace base
}  // namespace android

#define NS_PER_S 1000000000LL
static inline int64_t to_ns(const timespec& ts) {
  return static_cast<int64_t>(ts.tv_sec) * NS_PER_S + ts.tv_nsec;
}

/* Bionic reads /proc to see whether a thread sleeps. */
#ifdef __vita__
#define gettid() static_cast<pid_t>(sceKernelGetThreadId())
static inline bool pte_thread_sleeps(pid_t tid) {
  SceKernelThreadInfo info;
  info.size = sizeof(info);
  return sceKernelGetThreadInfo(tid, &info) >= 0 &&
         (info.status & SCE_THREAD_WAITING) != 0;
}
#else
#define gettid() static_cast<pid_t>(vpthread_self())
static inline bool pte_thread_sleeps(pid_t) {
  usleep(50000);
  return true;
}
#endif
static inline void WaitUntilThreadSleep(std::atomic<pid_t>& tid) {
  while (tid == 0) usleep(1000);
  while (!pte_thread_sleeps(tid)) usleep(1000);
}

/* Bionic allocates stacks with mmap. */
#define SKIP_WITH_HWASAN ((void)0)
#define untag_address(address) (address)
#ifdef __vita__
#include <malloc.h>
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_PRIVATE 2
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS
#define MAP_FAILED (reinterpret_cast<void*>(-1))
static inline void* mmap(void*, size_t size, int, int, int, off_t) {
  void* memory = memalign(4096, size);
  return memory == nullptr ? MAP_FAILED : memory;
}
static inline int munmap(void* memory, size_t) {
  free(memory);
  return 0;
}
/* newlib declares it only. */
#define getpagesize() 4096
#else
#include <sys/mman.h>
/* The page size of the Vita, which the library describes. */
#undef getpagesize
#define getpagesize() 4096
#endif

/* Only the default priority protocol exists. */
#ifndef PTHREAD_PRIO_NONE
#define PTHREAD_PRIO_NONE 0
#define PTHREAD_PRIO_INHERIT 1
#endif
#undef pthread_mutexattr_setprotocol
#define pthread_mutexattr_setprotocol(attributes, protocol)                   \
  ((protocol) == PTHREAD_PRIO_NONE ? 0 : ENOTSUP)

#ifndef PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP PTHREAD_RECURSIVE_MUTEX_INITIALIZER
#endif
#ifndef PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP
#define PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP PTHREAD_ERRORCHECK_MUTEX_INITIALIZER
#endif
#ifndef CLOCK_PROCESS_CPUTIME_ID
#define CLOCK_PROCESS_CPUTIME_ID static_cast<clockid_t>(2)
#endif

#endif
