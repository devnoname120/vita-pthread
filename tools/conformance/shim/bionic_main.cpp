// Runs the one test this program was built for.
#include "bionic_tests.h"

#ifndef PTE_GTEST_ONLY
#error PTE_GTEST_ONLY names the test to run
#endif

#ifdef __vita__
#undef __emutls_get_address
extern "C" void* pte_test_emutls_get_address(void* variable) {
  return __emutls_get_address(variable);
}
#endif

namespace testing {
namespace internal {

static Test* (*selected)();
static std::atomic<bool> failed;
static std::atomic<bool> skipped;

void Register(const char* suite, const char* name, Test* (*create)()) {
  if (std::string(suite) + "." + name == PTE_GTEST_ONLY) selected = create;
}

void Fail(const char* file, int line, const std::string& message) {
  failed = true;
  printf("%s:%d: %s\n", file, line, message.c_str());
}

void Skip(const std::string& message) {
  skipped = true;
  printf("skipped: %s\n", message.c_str());
}

}  // namespace internal
}  // namespace testing

int main() {
  using namespace testing::internal;

  if (selected == nullptr) {
    printf("%s was not built\n", PTE_GTEST_ONLY);
    return 1;
  }
  // GoogleTest uses a key of its own, which one of the tests relies on.
  pthread_key_t key;
  if (pthread_key_create(&key, nullptr) != 0) return 1;

  testing::Test* test = selected();
  test->SetUp();
  if (!failed) test->TestBody();
  test->TearDown();
  delete test;
  // A test that skipped itself proved nothing; it belongs in the skip list.
  return failed || skipped ? 1 : 0;
}
