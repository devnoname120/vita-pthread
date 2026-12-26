#!/bin/sh
# Checks how other projects find and link the library.  Runs where VitaSDK is
# installed:
#     check-package.sh <source directory> <prefix it is installed to>
# A project that asks for this library must get all of it and nothing of
# VitaSDK's.  Any other project must get VitaSDK's.
set -eu

source=$(CDPATH= cd -- "$1" && pwd -P)
prefix=$(CDPATH= cd -- "$2" && pwd -P)
bin=$VITASDK/bin/arm-vita-eabi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
result=0

fail()
{
    echo "check-package: $1" >&2
    result=1
}

# std::call_once throws unless C++ threads are on, and does not by itself make
# the linker look into a library.
cat > "$work/use.cpp" <<'END'
#include <mutex>
#include <pthread.h>
std::once_flag flag;
int main()
{
    int called = 0;
    std::call_once(flag, [&] { called = 1; });
    return called;
}
END

# expect <what> <program> <map> <on|off> <ours|sdk|none>
expect()
{
    threads=off
    "$bin-nm" "$2" | grep -qE ' [TW] pthread_cancel$' && threads=on
    # Members of the archives that went into the program.
    ours=$(grep -cE '^ \.text.*pte_[a-z_]+\.c\.obj' "$3" || true)
    sdk=$(grep -cE "^ \\.text.*arm-vita-eabi/lib/libpthread\\.a" "$3" || true)
    from=none
    [ "$ours" -eq 0 ] || from=ours
    [ "$sdk" -eq 0 ] || from=sdk
    [ "$ours" -eq 0 ] || [ "$sdk" -eq 0 ] || from=both
    [ "$threads $from" = "$4 $5" ] ||
        fail "$1: threads $threads from $from, expected $4 from $5"
}

# project <name> <line that asks for the library> <threads> <from> <from, twice>
project()
{
    mkdir "$work/$1"
    cat > "$work/$1/CMakeLists.txt" <<END
cmake_minimum_required(VERSION 3.20)
project(consumer C CXX)
$2
add_executable(plain ../use.cpp)
target_link_libraries(plain pthread -Wl,-Map=plain.map)
add_executable(twice ../use.cpp)
target_link_libraries(twice pthread -pthread -Wl,-Map=twice.map)
END
    if ! cmake -S "$work/$1" -B "$work/$1/build" \
            -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
            $where > "$work/log" 2>&1 ||
            ! cmake --build "$work/$1/build" >> "$work/log" 2>&1; then
        fail "$1 does not build: $(tail -5 "$work/log")"
        return
    fi
    expect "$1, pthread" "$work/$1/build/plain" "$work/$1/build/plain.map" \
        "$3" "$4"
    expect "$1, pthread and -pthread" "$work/$1/build/twice" \
        "$work/$1/build/twice.map" on "$5"
}

# CMake finds packages inside VitaSDK by itself.
where=
[ "$prefix" = "$(CDPATH= cd -- "$VITASDK/arm-vita-eabi" && pwd -P)" ] ||
    where="-Dvita-pthread_DIR=$prefix/lib/cmake/vita-pthread"
project find_package "find_package(vita-pthread REQUIRED)" on ours ours
project add_subdirectory "add_subdirectory(\"$source\" vita-pthread)" \
    on ours ours
project unaware "" off none sdk

# pkg-config, for projects without CMake.  The options are meant to be split.
if command -v pkg-config > /dev/null; then
    flags=$(PKG_CONFIG_LIBDIR=$prefix/lib/pkgconfig \
        pkg-config --define-prefix --static --cflags --libs vita-pthread)
    # shellcheck disable=SC2086
    "$bin-g++" "$work/use.cpp" -o "$work/use" $flags -Wl,-Map="$work/map" &&
        expect pkg-config "$work/use" "$work/map" on ours ||
        fail "pkg-config: does not link"
fi

[ "$result" -ne 0 ] || echo "check-package: passed"
exit "$result"
