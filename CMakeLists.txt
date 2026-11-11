cmake_minimum_required(VERSION 3.20)

project(vita-pthread VERSION 0.1.0 LANGUAGES C CXX)

option(PTE_BUILD_TESTS "Build host tests" ON)
option(PTE_BUILD_VITA_TESTS "Build Vita tests" OFF)
set(PTE_SANITIZE "" CACHE STRING "Comma-separated sanitizers")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(VitaPthreadWarnings)

add_library(vita-pthread-abi-c OBJECT tests/abi/header_c.c)
set_target_properties(vita-pthread-abi-c PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO
)
target_include_directories(vita-pthread-abi-c BEFORE PRIVATE
    tests/abi/freestanding
    include
)
target_compile_features(vita-pthread-abi-c PRIVATE c_std_11)
target_compile_options(vita-pthread-abi-c PRIVATE -nostdinc)
pte_enable_warnings(vita-pthread-abi-c)

add_library(vita-pthread-abi-cpp OBJECT tests/abi/header_cpp.cpp)
set_target_properties(vita-pthread-abi-cpp PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
)
target_include_directories(vita-pthread-abi-cpp BEFORE PRIVATE
    tests/abi/freestanding
    include
)
target_compile_features(vita-pthread-abi-cpp PRIVATE cxx_std_17)
target_compile_options(vita-pthread-abi-cpp PRIVATE -nostdinc)
pte_enable_warnings(vita-pthread-abi-cpp)

if(PTE_BUILD_TESTS)
    enable_testing()

    add_executable(vita-pthread-tests
        src/pte_attr.c
        src/pte_barrier.c
        src/pte_cancel.c
        src/pte_cond.c
        src/pte_error.c
        src/pte_mutex.c
        src/pte_once.c
        src/pte_park.c
        src/pte_registry.c
        src/pte_runtime.c
        src/pte_rwlock.c
        src/pte_sched.c
        src/pte_sem.c
        src/pte_spin.c
        src/pte_thread.c
        src/pte_time.c
        src/pte_tsd.c
        tests/host/pte_backend_host.c
        tests/host/test_backend.c
        tests/host/test_barrier.c
        tests/host/test_cancel.c
        tests/host/test_cond.c
        tests/host/test_foundation.c
        tests/host/test_main.c
        tests/host/test_mutex.c
        tests/host/test_once.c
        tests/host/test_registry.c
        tests/host/test_rwlock.c
        tests/host/test_sched.c
        tests/host/test_sem.c
        tests/host/test_thread.c
        tests/host/test_time.c
        tests/host/test_tsd.c
    )
    target_include_directories(vita-pthread-tests PRIVATE src tests/host)
    target_compile_features(vita-pthread-tests PRIVATE c_std_11)
    target_compile_definitions(vita-pthread-tests PRIVATE PTE_HOST_TEST=1)
    pte_enable_warnings(vita-pthread-tests)
    if(PTE_SANITIZE)
        target_compile_options(vita-pthread-tests PRIVATE
            "-fsanitize=${PTE_SANITIZE}"
            -fno-omit-frame-pointer
        )
        target_link_options(vita-pthread-tests PRIVATE
            "-fsanitize=${PTE_SANITIZE}"
        )
    endif()

    add_test(NAME vita-pthread-tests COMMAND vita-pthread-tests)
endif()
