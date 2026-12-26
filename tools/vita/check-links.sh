#!/bin/sh
# Checks how programs link with the library.  Runs where VitaSDK is installed:
#     check-links.sh <libpthread.a>
set -eu

archive=$1
bin=$VITASDK/bin/arm-vita-eabi
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd -P)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/lib"
cp "$archive" "$work/lib/libpthread.a"
result=0

fail()
{
    echo "check-links: $1" >&2
    result=1
}

functions()
{
    "$bin-nm" "$1" 2>/dev/null | awk '$2 ~ /^[TW]$/ { print $3 }' |
        grep -E '^(pthread_|sem_|sched_|__sched_|ftime$)' | sort -u
}

# 1. A program for the SDK's library finds every function in this one.
#    pthread_setup is internal to the SDK's.
functions "$VITASDK/arm-vita-eabi/lib/libpthread.a" |
    grep -vx pthread_setup > "$work/sdk"
functions "$archive" > "$work/own"
missing=$(comm -23 "$work/sdk" "$work/own" | tr '\n' ' ')
[ -s "$work/sdk" ] || fail "found no functions in the SDK's library"
[ -z "$missing" ] || fail "missing functions: $missing"

# 2. With a plain -lpthread, one use of the library brings in everything that
#    libstdc++ and libgcc refer to weakly.  Without -q the linker drops weak
#    symbols it did not find, and there would be nothing to see.
for name in libstdc++.a libsupc++.a libgcc.a; do
    "$bin-nm" "$("$bin-g++" -print-file-name=$name)" 2>/dev/null
done | awk '$1 == "w" && $2 ~ /^(pthread_|sched_)/ { print $2 }' |
    sort -u > "$work/weak"
[ -s "$work/weak" ] || fail "found no weak references in libstdc++"
for use in pthread_create pthread_mutex_lock pthread_self sem_post; do
    {
        echo "#include <pthread.h>"
        echo "#include <semaphore.h>"
        # libgcc has internal names that no library defines.
        grep -xFf "$work/own" "$work/weak" |
            sed 's/.*/#pragma weak &/'
        echo "extern \"C\" { void *volatile sink; }"
        echo "int main() { sink = (void *)&$use;"
        grep -xFf "$work/own" "$work/weak" | grep -vx "$use" |
            sed 's/.*/sink = (void *)\&&;/'
        echo "}"
    } | sed "/^#pragma weak $use\$/d" > "$work/use.cpp"
    "$bin-g++" -I"$root/include" -O1 "$work/use.cpp" -o "$work/use.elf" \
        -Wl,-q -L"$work/lib" -lpthread
    left=$("$bin-nm" "$work/use.elf" |
        awk '$1 == "w" && $2 ~ /^(pthread_|sched_)/ { print $2 }' | tr '\n' ' ')
    [ -z "$left" ] || fail "$use leaves out: $left"
done

# 3. The library may be named again as a whole after a plain -lpthread took it.
#    thread_local alone takes it, through __emutls_get_address.
link()
{
    what=$1
    shift
    "$bin-g++" -I"$root/include" -O1 "$work/use.cpp" -o "$work/use.elf" \
        -Wl,-q -L"$work/lib" "$@" 2> "$work/errors" ||
        fail "$what: $(grep -c 'multiple definition' "$work/errors") duplicates,
$(head -5 "$work/errors")"
}
twice()
{
    link "$1, -lpthread" -lpthread
    link "$1, -lpthread -pthread" -lpthread -pthread
    link "$1, -lpthread and the whole archive" -lpthread \
        -Wl,--whole-archive -lpthread -Wl,--no-whole-archive
}
cat > "$work/use.cpp" <<'END'
#include <thread>
int main() { std::thread([] {}).join(); }
END
twice std::thread
cat > "$work/use.cpp" <<'END'
extern int next();
thread_local int value = next();
int next() { return 1; }
int main() { return value; }
END
twice thread_local

# 4. A program may bring its own version of a function.
cat > "$work/use.cpp" <<'END'
#include <pthread.h>
#include <thread>
extern "C" int pthread_once(pthread_once_t *, void (*)(void)) { return 77; }
extern "C" int pthread_mutex_lock(pthread_mutex_t *) { return 77; }
int main() { std::thread([] {}).join(); return pthread_once(0, 0); }
END
twice "own functions"

# 5. Where a function here takes the place of one in newlib, everything else in
#    that object of newlib has to be here too.  Otherwise a program that needs
#    the rest gets the object, and its version wins because it is not weak.
"$bin-nm" "$archive" 2>/dev/null | awk '$2 ~ /^[TW]$/ { print $3 }' |
    sort -u > "$work/all"
"$bin-nm" -A "$("$bin-gcc" -print-file-name=libc.a)" 2>/dev/null |
    awk '$2 == "T" { split($1, place, ":"); print place[2], $3 }' |
    awk 'NR == FNR { own[$1] = 1; next }
         { if ($2 in own) shared[$1] = $2; else other[$1] = $2 }
         END { for (member in shared) if (member in other)
                   print shared[member], "in", member, "with", other[member] }' \
        "$work/all" - > "$work/hidden"
[ ! -s "$work/hidden" ] || fail "newlib wins: $(cat "$work/hidden")"

[ "$result" -ne 0 ] || echo "check-links: passed ($(wc -l < "$work/weak") weak" \
    "references, $(wc -l < "$work/sdk") SDK functions)"
exit "$result"
