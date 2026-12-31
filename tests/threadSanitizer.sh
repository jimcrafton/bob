#!/bin/bash
# Runs the programs that use threads under ThreadSanitizer, on Linux, in WSL or on macOS (docs/building.md, "Linux"
# and "macOS"):
#   tests/threadSanitizer.sh [times, 1] [at once, 8]
# The runtime and the code bobc generates are both checked: bobc writes a program's LLVM code, LLVM's `opt` adds
# the checks, and clang links it with a runtime built with -fsanitize=thread. Needs clang, and a release build of bobc:
# x64-release on Windows, mac-release on macOS. BOBC, OPT and CLANG name others. Ends with 1 if anything was reported, or a program ended otherwise than it should.
set -u
cd "$(dirname "$0")/.."
export times=${1:-1} jobs=${2:-8} out=out/threadSanitizer
llvmOf() { sed -n 's/^LLVM_DIR:[A-Z]*=//p' "$1/CMakeCache.txt" | tr -d '\r' | sed 's|/lib/cmake/llvm$||'; }
if [ "$(uname)" = Darwin ]; then
    # The checks and the library they call are from one LLVM: Xcode's clang has another.
    llvm=$(llvmOf out/build/mac-release)
    export system=macos BOBC=${BOBC:-out/build/mac-release/bin/bobc} OPT=${OPT:-$llvm/bin/opt} CLANG=${CLANG:-$llvm/bin/clang++}
    # With its main, which is an ordinary one, and without the heap of the runtime inside bobc and what only libraries need.
    platformFiles=$(ls src/runtime/platform/macos/macos*.cpp | grep -vE 'macos(HeapBlocks|Library|Images)')
    export compile="-isysroot $(xcrun --show-sdk-path) -mmacosx-version-min=14.4"
    # As bobc links (driver/linker.cpp, buildMachOArguments).
    export link="$compile -Wl,-alias,_bobRuntimeTrap,_bobCompilerDiagnostic"
    versions="tests/programs/runMacos tests/programs/runLinux" skipped="hardware trapInterruptBound"   # x86-64
else
    export system=linux BOBC=${BOBC:-out/build/x64-release/bin/bobc.exe} CLANG=${CLANG:-clang++} compile= link=
    export OPT=${OPT:-$(wslpath "$(llvmOf out/build/x64-release)")/bin/opt.exe}
    platformFiles="$(ls src/runtime/platform/linux/linux*.cpp) $out/runtime/main.cpp"
    versions=tests/programs/runLinux skipped=payloadEnumsManaged   # LX-12
fi
skipped+=" trapStackOverflow trapDeepRecursion"   # ThreadSanitizer reports an overflow itself
rm -rf "$out"
mkdir -p "$out"/{runtime,programs,runs}
# macOS has no `timeout`.
limited() { if [ "$system" = macos ]; then perl -e 'alarm 120; exec @ARGV or exit 127' "$@"; else timeout 120 "$@"; fi; }

flags="-std=c++20 -O1 -g -fPIE -fsanitize=thread -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-builtin-strlen
    -Isrc/runtime/include -Isrc/shared -Isrc/runtime/core -Isrc/runtime/platform $compile"
export flags
# The system's own start-up, as ThreadSanitizer needs it, and its memcpy.
[ "$system" = macos ] || echo 'extern "C" [[noreturn]] void bobLinuxMain(int, char**, char**);
int main(int count, char** arguments) { bobLinuxMain(count, arguments, nullptr); }' > "$out/runtime/main.cpp"
ls src/runtime/core/*.cpp src/runtime/platform/common/{pageHeap,stackOverflow}.cpp $platformFiles |
    xargs -P "$jobs" -I{} bash -c '$CLANG $flags -c {} -o $out/runtime/$(basename {} .cpp).o' || exit 1
$CLANG $compile -x assembler-with-cpp -c src/runtime/platform/$system/msgSend.S -o "$out/runtime/msgSend.o" || exit 1

build() {
    local name=$(basename "$1" .bob) base
    base=$out/programs/$name
    { "$BOBC" --target=$system -O0 --dump-llvm "$1" > "$base.ll" &&
        "$OPT" -S -passes='forceattrs,tsan-module,function(tsan)' -force-attribute=sanitize_thread "$base.ll" -o "$base.checked.ll" &&
        "$BOBC" --target=$system -O0 -c "$base.checked.ll" -o "$base.o" &&
        $CLANG $link -fsanitize=thread "$base.o" "$out"/runtime/*.o -o "$base"; } 2> "$base.log" ||
        { echo "$name wasn't built:"; head -5 "$base.log"; return 1; }
}

# run <what to call it> <the exit code it should have> <number> <program> [argument]
run() {
    local log=$out/runs/$1.$3 code=0
    TSAN_OPTIONS=exitcode=66 limited "$out/programs/$4" "${@:5}" > "$log" 2>&1 || code=$?
    if [ "$code" != "$2" ] || grep -q "ThreadSanitizer" "$log"; then
        echo "FAILED $1, run $3: ended with $code, not $2 ($log)"
    else
        echo "ok"
        rm "$log"
    fi
}
export -f build run limited

# Versions for the system take the place of the programs that call Windows (tests/runProgramTests.cpp).
programs=$(for file in $(for folder in $versions; do ls $folder/*.bob; done) $(grep -lE '\bstart\b|startOnNewThread|async|xecutor|runsOn|Tasks|TaskPool|Semaphore|mutex|threadLocal|shareable|Thread ' tests/programs/run/*.bob); do
    name=$(basename "$file")
    for folder in $versions; do
        [ "$file" = "$folder/$name" ] && break
        [ -e "$folder/$name" ] && continue 2
    done
    case " $skipped " in (*" ${name%.bob} "*) ;; (*) echo "$file" ;; esac
done)
echo "$programs" | xargs -P "$jobs" -I{} bash -c 'build {}' || exit 1
$CLANG $flags $link src/runtime/linux/tests/program.cpp $(ls "$out"/runtime/*.o) -o "$out/programs/runtimeTests" || exit 1

{
    for file in $programs; do
        code=$(sed -nE 's/^# expect-exit: (-?[0-9]+).*/\1/p' "$file" | head -1)
        echo "$(basename "$file" .bob) $((${code:-0} & 255))"
    done
    echo "runtimeThreads 0 runtimeTests threads"
    echo "runtimeForeign 0 runtimeTests foreign"
} > "$out/list.txt"
# Round by round, so that different programs run beside each other.
for i in $(seq "$times"); do
    while read -r name code program argument; do
        echo "$name $code $i ${program:-$name}${argument:+ $argument}"   # a space at the end would join two lines
    done < "$out/list.txt"
done | xargs -P "$jobs" -L1 bash -c 'run "$@"' _ > "$out/results.txt"

grep -v '^ok' "$out/results.txt"
grep -h 'SUMMARY' "$out"/runs/* 2> /dev/null | sort | uniq -c | sort -rn | head -20
good=$(grep -c '^ok' "$out/results.txt")
all=$(($(wc -l < "$out/list.txt") * times))
echo "$(($(wc -l < "$out/list.txt"))) programs, $times times each: $good of $all runs without a report"
[ "$good" = "$all" ]
