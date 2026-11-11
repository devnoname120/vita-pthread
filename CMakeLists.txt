cmake_minimum_required(VERSION 3.20)

project(vita-pthread VERSION 0.1.0 LANGUAGES C CXX)

if(VITA OR CMAKE_SYSTEM_NAME STREQUAL "Vita")
    set(PTE_IS_VITA TRUE)
    set(PTE_BUILD_TESTS_DEFAULT OFF)
else()
    set(PTE_IS_VITA FALSE)
    set(PTE_BUILD_TESTS_DEFAULT ON)
endif()

option(PTE_BUILD_TESTS "Build host tests" ${PTE_BUILD_TESTS_DEFAULT})
option(PTE_BUILD_VITA_TESTS "Build Vita tests" OFF)
option(PTE_BUILD_CONFORMANCE_HOST "Build the prefixed host conformance library" OFF)
set(PTE_SANITIZE "" CACHE STRING "Comma-separated sanitizers")

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(VitaPthreadWarnings)

set(PTE_CORE_SOURCES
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
)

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

add_library(vita-pthread-abi-predefined OBJECT
    tests/abi/header_predefined.c
)
set_target_properties(vita-pthread-abi-predefined PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO
)
target_include_directories(vita-pthread-abi-predefined BEFORE PRIVATE
    tests/abi/freestanding
    include
)
target_compile_features(vita-pthread-abi-predefined PRIVATE c_std_11)
target_compile_options(vita-pthread-abi-predefined PRIVATE -nostdinc)
pte_enable_warnings(vita-pthread-abi-predefined)

function(pte_configure_vita_stub target)
    target_include_directories(${target} BEFORE PRIVATE
        tests/vita/stub/include
        tests/abi/freestanding
        tests/vita/stub
        include
        src
    )
    target_compile_features(${target} PRIVATE c_std_11)
    target_compile_options(${target} PRIVATE -nostdinc)
    pte_enable_warnings(${target})
endfunction()

if(NOT PTE_IS_VITA)
    add_library(vita-pthread-target-stub-objects OBJECT
        ${PTE_CORE_SOURCES}
        src/backend/pte_backend_vita.c
    )
    pte_configure_vita_stub(vita-pthread-target-stub-objects)

    add_library(pthread STATIC
        $<TARGET_OBJECTS:vita-pthread-target-stub-objects>
    )

    add_executable(vita-pthread-backend-contract
        $<TARGET_OBJECTS:vita-pthread-target-stub-objects>
        tests/vita/backend_contract.c
        tests/vita/stub/sce_stubs.c
    )
    pte_configure_vita_stub(vita-pthread-backend-contract)

    add_executable(vita-pthread-backend-stub-tests
        $<TARGET_OBJECTS:vita-pthread-target-stub-objects>
        tests/vita/backend_stub_test.c
        tests/vita/stub/sce_stubs.c
    )
    pte_configure_vita_stub(vita-pthread-backend-stub-tests)

    add_executable(vita-pthread-vita-runner-stub
        $<TARGET_OBJECTS:vita-pthread-target-stub-objects>
        tests/vita/main.c
        tests/vita/stub/sce_stubs.c
    )
    pte_configure_vita_stub(vita-pthread-vita-runner-stub)
else()
    add_library(pthread STATIC
        ${PTE_CORE_SOURCES}
        src/backend/pte_backend_vita.c
    )
    target_include_directories(pthread
        PUBLIC include
        PRIVATE src
    )
    target_compile_features(pthread PRIVATE c_std_11)
    pte_enable_warnings(pthread)
    target_link_libraries(pthread PUBLIC
        SceKernelThreadMgr_stub
        SceProcessmgr_stub
    )
    install(TARGETS pthread ARCHIVE DESTINATION lib)
    install(DIRECTORY include/ DESTINATION include)
endif()

if(PTE_BUILD_VITA_TESTS)
    if(NOT (VITA OR CMAKE_SYSTEM_NAME STREQUAL "Vita"))
        message(FATAL_ERROR
            "PTE_BUILD_VITA_TESTS requires the VitaSDK toolchain")
    endif()
    if(NOT COMMAND vita_create_self)
        if(DEFINED VITASDK)
            include("${VITASDK}/share/vita.cmake" REQUIRED)
        elseif(DEFINED ENV{VITASDK})
            include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)
        else()
            message(FATAL_ERROR
                "VITASDK must identify the VitaSDK installation")
        endif()
    endif()

    add_executable(vita-pthread-vita-tests tests/vita/main.c)
    target_include_directories(vita-pthread-vita-tests PRIVATE include)
    target_compile_features(vita-pthread-vita-tests PRIVATE c_std_11)
    pte_enable_warnings(vita-pthread-vita-tests)
    target_link_libraries(vita-pthread-vita-tests PRIVATE pthread)

    vita_create_self(vita-pthread-tests.self vita-pthread-vita-tests)
    vita_create_vpk(vita-pthread-tests.vpk VPTST0001
        vita-pthread-tests.self
        VERSION 01.00
        NAME "Vita pthread stress"
    )
endif()

if(PTE_BUILD_TESTS AND PTE_IS_VITA)
    message(FATAL_ERROR "PTE_BUILD_TESTS is host-only; disable it for Vita")
endif()

if(PTE_BUILD_CONFORMANCE_HOST)
    if(PTE_IS_VITA)
        message(FATAL_ERROR
            "PTE_BUILD_CONFORMANCE_HOST requires a native host toolchain")
    endif()
    add_library(vita-pthread-conformance-host STATIC
        ${PTE_CORE_SOURCES}
        tests/host/pte_backend_host.c
    )
    target_include_directories(vita-pthread-conformance-host PRIVATE
        src
        tests/host
    )
    target_compile_features(vita-pthread-conformance-host PRIVATE c_std_11)
    target_compile_definitions(vita-pthread-conformance-host PRIVATE
        PTE_HOST_TEST=1
    )
    pte_enable_warnings(vita-pthread-conformance-host)
endif()

if(PTE_BUILD_TESTS)
    enable_testing()

    add_executable(vita-pthread-tests
        ${PTE_CORE_SOURCES}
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
        tests/host/test_stress.c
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
    add_test(NAME vita-pthread-backend-stub-tests
             COMMAND vita-pthread-backend-stub-tests)
    set_tests_properties(vita-pthread-tests PROPERTIES TIMEOUT 1800)
endif()
