"""Builds and tests bob on this machine: on Windows, with Linux through WSL, or on macOS (docs/building.md, "Checks
before pushing").

    python tools/check.py              everything
    python tools/check.py --quick      no sanitizers, no fuzzing
    python tools/check.py --windows    only the Windows part (--linux: only the Linux part)

On macOS, where it's python3, there's one part.
"""

import argparse
import os
import re
import signal
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

root = Path(__file__).resolve().parent.parent
logs = root / "out" / "check"
# The two parts run at the same time and share the processors.
jobs = max(2, (os.cpu_count() or 4) // 2)
shards = 4
fuzzSeconds = 300
# What a step's script exits with to be skipped. Not 77, which is libFuzzer's for a finding.
skipCode = 200

linuxSetup = r"""
set -eo pipefail
cache="$HOME/.cache/bob-check"
mkdir -p "$cache"
for tool in clang++ ninja; do
    command -v $tool > /dev/null || { echo "WSL has no $tool: sudo apt-get install ninja-build clang"; exit 1; }
done
if [ -x "$cache/cmake/bin/cmake" ]; then
    export PATH="$cache/cmake/bin:$PATH"
elif ! printf '3.30\n%s\n' "$(cmake --version 2> /dev/null | sed -n '1s/.* //p')" | sort -CV; then
    python3 -m venv "$cache/cmake"
    "$cache/cmake/bin/pip" -q install "cmake>=3.30"
    export PATH="$cache/cmake/bin:$PATH"
fi
"""

toolingFunction = r"""
toolingTests() {   # <folder> <shards> <flags>
    cmake -S . -B "$cache/$1" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_CXX_COMPILER="${clang:-clang++}" \
        -DCMAKE_CXX_SCAN_FOR_MODULES=OFF -DBOB_TOOLING_ONLY=ON "-DCMAKE_CXX_FLAGS=$3"
    cmake --build "$cache/$1" -j $jobs
    pids=()
    for ((i = 0; i < $2; ++i)); do
        GTEST_TOTAL_SHARDS=$2 GTEST_SHARD_INDEX=$i "$cache/$1/bin/bobToolingTests" --gtest_brief=1 > "$cache/$1/shard$i.log" 2>&1 &
        pids+=($!)
    done
    failed=0
    for ((i = 0; i < $2; ++i)); do
        wait "${pids[$i]}" || failed=1
        cat "$cache/$1/shard$i.log"
    done
    return $failed
}
"""

coreCheck = r"""
if grep -rnE '_WIN32|_WIN64|__linux__|__APPLE__|_MSC_VER|__clang__|__GNUC__' src/runtime/core \
     --include='*.cpp' --include='*.h' --include='*.inc' | grep -vE '^src/runtime/core/(atomics|intrinsics)\.h:'; then
    echo "src/runtime/core checks the OS or compiler outside atomics.h and intrinsics.h"
    exit 1
fi
"""

runtimeTests = r"""
for preset in $system-release $system-debug; do
    (cd src/runtime/$system && cmake --preset $preset && cmake --build --preset $preset -j $jobs)
    ctest --test-dir out/build/$preset --output-on-failure
done
"""

oldGlibc = r"""
if ! command -v docker > /dev/null || ! docker info > /dev/null 2>&1; then
    echo "no Docker in WSL"
    exit $skipCode
fi
for preset in linux-release linux-debug; do
    docker run --rm -v "$PWD/out/build/$preset/tests:/tests:ro" almalinux:9 /tests/bobRuntimeTests /tests/bobRuntimeProgram
done
"""

corpus = r"""
"$cache/tooling/bin/bobToolingTests" --gtest_brief=1 --gtest_filter=Tooling.RunProgramsHaveNoErrors
"""

fuzz = r"""
(cd tests/fuzz && cmake --preset $system-fuzz -B "$cache/fuzz" -DCMAKE_CXX_COMPILER="${clang:-clang++}")
cmake --build "$cache/fuzz" -j $jobs
ulimit -s $stackSize
rm -rf "$cache/corpus"
mkdir -p "$cache/corpus" out/fuzz/found
# By `folder`, which is `cache` without a space in it: with -fork libFuzzer runs itself through a shell, unquoted.
# Its own two threads aren't leaks.
printf 'leak:fuzzer::StartRssThread\nleak:fuzzer::FuzzWithFork\n' > "$cache/fuzz.leaks"
LSAN_OPTIONS="suppressions=$folder/fuzz.leaks" "$folder/fuzz/bobFuzz" "$folder/corpus" tests/fuzz/seeds tests/programs/run -dict=tests/fuzz/bob.dict \
    -artifact_prefix=out/fuzz/found/ -max_len=20000 -timeout=60 -rss_limit_mb=3000 -max_total_time=$fuzzSeconds \
    -fork=4 -ignore_ooms=0 -ignore_timeouts=0 2>&1 | tee "$cache/fuzz.log"
# On macOS its exit code can be 0 after a finding, and when it couldn't start.
grep -aq 'INFO: exiting: 0 ' "$cache/fuzz.log" || { echo "ERROR: the fuzzing found something, or didn't run"; exit 1; }
"""

macosSetup = r"""
set -eo pipefail
cache="$PWD/out/build/mac-check"
mkdir -p "$cache"
# Xcode's clang has no libFuzzer.
clang="${BOB_LLVM_ROOT:-/opt/homebrew/opt/llvm}/bin/clang++"
export ASAN_OPTIONS=detect_leaks=1   # as by default on Linux
for tool in cmake ninja "$clang"; do
    command -v "$tool" > /dev/null || { echo "no $tool: brew install cmake ninja llvm lld"; exit 1; }
done
"""

macosBuild = r"""
cmake --preset mac-release -DBOB_BUILD_TESTS=ON
cmake --build --preset mac-release -j $jobs
"""


class Checks:
    def __init__(self):
        self.lock = threading.Lock()
        self.results = {}
        self.processes = set()
        self.stopped = False

    def step(self, name, run, after=()):
        """Runs one step and prints its line. `after`: steps that must have passed."""
        if any(self.results.get(other) != "pass" for other in after):
            self.report(name, "not run", 0, "needs " + ", ".join(after))
            return
        log = logs / (re.sub(r"[^A-Za-z0-9]+", "-", name).strip("-") + ".log")
        begin = time.monotonic()
        try:
            code = run(log)
        except Exception as problem:
            code = 1
            log.write_text(str(problem), encoding="utf8")
        text = log.read_text(encoding="utf8", errors="replace").replace("\0", "")
        lines = [line for line in text.splitlines() if line.strip()]
        elapsed = time.monotonic() - begin
        if code == skipCode:
            self.report(name, "skipped", elapsed, lines[-1] if lines else "")
        elif code != 0:
            self.report(name, "FAIL", elapsed, str(log), lines)
        else:
            self.report(name, "pass", elapsed, testCounts(text))

    def report(self, name, result, elapsed, note, lines=()):
        with self.lock:
            self.results[name] = result
            if self.stopped:
                return
            print(f"{result:8} {duration(elapsed):>7}  {name}" + (f"  ({note})" if note else ""), flush=True)
            shown = [line for line in lines if re.search(r"\bFAILED\b|\berror\b|ERROR|: Failure", line)][:15] or lines[-15:]
            for line in shown:
                print("    " + line[:200], flush=True)

    def call(self, command, log, environment=None, script=None):
        with open(log, "wb") as output:
            with self.lock:
                if self.stopped:
                    return 1
                process = subprocess.Popen(command, cwd=root, env=environment, stdout=output, stderr=subprocess.STDOUT,
                                           stdin=subprocess.PIPE if script is not None else subprocess.DEVNULL,
                                           start_new_session=os.name != "nt")
                self.processes.add(process)
            process.communicate(script)
            with self.lock:
                self.processes.discard(process)
        return process.returncode

    def stop(self):
        with self.lock:
            self.stopped = True
            for process in self.processes:
                if os.name == "nt":
                    subprocess.run(["taskkill", "/t", "/f", "/pid", str(process.pid)], capture_output=True)
                else:
                    try:
                        os.killpg(process.pid, signal.SIGTERM)   # with what it started
                    except ProcessLookupError:
                        pass


def duration(seconds):
    whole = round(seconds)
    return f"{whole // 60}m{whole % 60:02}s" if whole >= 60 else f"{seconds:.1f}s"


def testCounts(text):
    passed = sum(int(n) for n in re.findall(r"\[  PASSED  \] (\d+) test", text))
    skipped = sum(int(n) for n in re.findall(r"\[  SKIPPED \] (\d+) test", text))
    if passed == 0:
        return ""
    return f"{passed} tests" + (f", {skipped} skipped" if skipped else "")


def baseEnvironment():
    # A git hook's variables would send the git that CMake runs to bob's own repository.
    return {name: value for name, value in os.environ.items()
            if name.upper() not in ("GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_PREFIX", "GIT_COMMON_DIR")}


def windowsEnvironment():
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    studio = subprocess.run([str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
                            capture_output=True, text=True, check=True).stdout.strip()
    batch = Path(studio) / "VC/Auxiliary/Build/vcvars64.bat"
    lines = subprocess.run(f'cmd /c ""{batch}" >nul 2>&1 && set"', capture_output=True, text=True, env=baseEnvironment(), check=True).stdout
    return dict(line.split("=", 1) for line in lines.splitlines() if "=" in line[1:])


def shardedTests(checks, program, log):
    def shard(index):
        environment = dict(baseEnvironment(), GTEST_TOTAL_SHARDS=str(shards), GTEST_SHARD_INDEX=str(index))
        part = log.with_suffix(f".{index}.log")
        return checks.call([str(program), "--gtest_brief=1"], part, environment), part

    with ThreadPoolExecutor(shards) as pool:
        finished = list(pool.map(shard, range(shards)))
    log.write_bytes(b"\n".join(part.read_bytes() for _, part in finished))
    return max(abs(code) for code, _ in finished)


def checkTargets(checks, compiler, log):
    """The sample modules and programs, checked for every system; one of them has platform folders."""
    samples = root / "tests/programs"
    programs = [samples / "platform/app.bob", *sorted((samples / "modules").glob("*.bob"))]

    def check(program):
        part = log.with_suffix(f".{program.parent.name}-{program.stem}.log")
        return checks.call([str(compiler), "--check-targets=windows,linux,macos", str(program)], part, baseEnvironment()), part

    with ThreadPoolExecutor(shards) as pool:
        finished = list(pool.map(check, programs))
    log.write_bytes(b"\n".join(part.read_bytes() for _, part in finished))
    return max(abs(code) for code, _ in finished)


def bash(checks, command, setup, script, processors=jobs):
    def run(log):
        # In braces, so that bash has read all of it before a command can take its input.
        body = "{\n" + f"jobs={processors}\nfuzzSeconds={fuzzSeconds}\nskipCode={skipCode}\n" + setup + toolingFunction + script + "\nexit 0\n} < /dev/null\n"
        return checks.call([*command, "bash", "-s"], log, baseEnvironment(), body.encode("utf8"))
    return run


# Files that no build uses yet, and the roadmap task that adopts each.
waitingSources = {
    "src/runtime/platform/common/debugHeap.cpp": "P34-02",
    "src/runtime/platform/common/mallocHeap.cpp": "P34-03",
    "tests/runtimeFuzz/containerFuzz.cpp": "P34-03",
}


def sourcesNamed(folder):
    """The .cpp files under src/ and tests/ that CMake files name, on any system."""
    paths = [path for top in ("src", "tests") for path in (folder / top).rglob("*.cpp")]
    sources = {path.relative_to(folder).as_posix() for path in paths}
    lists = [path for pattern in ("CMakeLists.txt", "*.cmake") for top in ("src", "tests", "cmake") for path in (folder / top).rglob(pattern)]
    named = set()
    for path in [folder / "CMakeLists.txt", *lists]:
        text = re.sub(r"#.*", "", path.read_text(encoding="utf8"))
        for name in re.findall(r'[^\s"();=]+\.cpp\b', text):
            if "${" in name:
                end = "/" + name.rsplit("}", 1)[1].lstrip("/")
                named.update(source for source in sources if ("/" + source).endswith(end))
                continue
            # A list can be included from, or its names put after, a folder above its own.
            for above in [path.parent, *path.parent.parents]:
                named.add(os.path.relpath(above / name, folder).replace(os.sep, "/"))
                if above == folder:
                    break
    return sources, sources & named


def checkSourcesBuilt(log, folder=root, waiting=waitingSources):
    sources, named = sourcesNamed(folder)
    problems = [f"{source}: no CMake file builds it; add it to one, or to waitingSources in tools/check.py with the task that adopts it"
                for source in sorted(sources - named - set(waiting))]
    problems += [f"{source}: a CMake file builds it, so take it off waitingSources" for source in sorted(named & set(waiting))]
    problems += [f"{source}: in waitingSources, but there's no such file" for source in sorted(set(waiting) - sources)]
    log.write_text("".join(f"ERROR: {problem}\n" for problem in problems), encoding="utf8")
    return 1 if problems else 0


def windowsPart(checks, linuxRuntimeDone, windowsDone):
    bin = root / "out/build/x64-release/bin"

    def build(log):
        environment = windowsEnvironment()
        cmake = f'cmake --preset x64-release && cmake --build --preset x64-release -j {jobs}'
        return checks.call(f'cmd /c "{cmake}"', log, environment)

    def tests(log):
        # They run programs with the Linux runtime, so not while it's being built.
        linuxRuntimeDone.wait()
        return shardedTests(checks, bin / "bobTests.exe", log)

    try:
        checks.step("windows: build, release", build)
        checks.step("windows: bobToolingTests", lambda log: checks.call([str(bin / "bobToolingTests.exe"), "--gtest_brief=1"], log, baseEnvironment()),
                    after=["windows: build, release"])
        checks.step("windows: samples, checked for every system", lambda log: checkTargets(checks, bin / "bobc.exe", log), after=["windows: build, release"])
        checks.step("windows: bobTests", tests, after=["windows: build, release"])
    finally:
        windowsDone.set()


def linuxPart(checks, linuxRuntimeDone, windowsDone, quick):
    def inWsl(script):
        return bash(checks, ["wsl.exe", "-e"], "system=linux\nstackSize=65536\nfolder=$HOME/.cache/bob-check\n" + linuxSetup, script)

    try:
        checks.step("linux: no OS checks in the runtime's core", inWsl(coreCheck))
        checks.step("linux: runtime and its tests", inWsl(runtimeTests))
    finally:
        linuxRuntimeDone.set()
    checks.step("linux: runtime on glibc 2.34", inWsl(oldGlibc), after=["linux: runtime and its tests"])
    checks.step("linux: tooling libraries, clang", inWsl('toolingTests tooling 4 ""'))
    checks.step("linux: run programs through the analyzer", inWsl(corpus), after=["linux: tooling libraries, clang"])
    if not quick:
        # bobTests runs programs in WSL too, and they time out when the sanitizers take all of it.
        windowsDone.wait()
        checks.step("linux: tooling libraries, ASan and UBSan",
                    inWsl('toolingTests sanitizers 6 "-fsanitize=address,undefined -fno-sanitize-recover=all"'))
        checks.step("linux: five minutes of fuzzing", inWsl(fuzz))


def macosPart(checks, quick):
    processors = os.cpu_count() or 4   # there's no other part to share them with
    bin = root / "out/build/mac-release/bin"

    def here(script):
        return bash(checks, [], "system=macos\nstackSize=65520\nfolder=out/build/mac-check\n" + macosSetup, script, processors)   # the most macOS allows

    build = "macos: build, release"
    checks.step("macos: no OS checks in the runtime's core", here(coreCheck))
    checks.step(build, here(macosBuild))
    checks.step("macos: runtime and its tests", here(runtimeTests))
    checks.step("macos: bobToolingTests", lambda log: checks.call([str(bin / "bobToolingTests"), "--gtest_brief=1"], log, baseEnvironment()),
                after=[build])
    checks.step("macos: samples, checked for every system", lambda log: checkTargets(checks, bin / "bobc", log), after=[build])
    checks.step("macos: bobTests", lambda log: shardedTests(checks, bin / "bobTests", log), after=[build])
    if not quick:
        checks.step("macos: threads under ThreadSanitizer", here("bash tests/threadSanitizer.sh"), after=[build])
        checks.step("macos: tooling libraries, ASan and UBSan",
                    here('toolingTests sanitizers 6 "-fsanitize=address,undefined -fno-sanitize-recover=all"'))
        checks.step("macos: five minutes of fuzzing", here(fuzz))


def main():
    parser = argparse.ArgumentParser(description="Builds and tests bob on this machine (docs/building.md).")
    part = parser.add_mutually_exclusive_group()
    part.add_argument("--windows", action="store_true", help="only the Windows part")
    part.add_argument("--linux", action="store_true", help="only the Linux part, through WSL")
    parser.add_argument("--quick", action="store_true", help="no sanitizers and no fuzzing")
    options = parser.parse_args()
    isMacos = sys.platform == "darwin"
    if os.name != "nt" and not isMacos:
        sys.exit("check.py runs on macOS, and on Windows, where it does the Linux part through WSL")
    if isMacos and (options.windows or options.linux):
        sys.exit("--windows and --linux are for Windows: on macOS there's one part")

    logs.mkdir(parents=True, exist_ok=True)
    checks = Checks()
    linuxRuntimeDone = threading.Event()
    windowsDone = threading.Event()
    begin = time.monotonic()
    parts = []
    if isMacos:
        parts.append(threading.Thread(target=macosPart, args=(checks, options.quick), daemon=True))
    elif not options.linux:
        parts.append(threading.Thread(target=windowsPart, args=(checks, linuxRuntimeDone, windowsDone), daemon=True))
    else:
        windowsDone.set()
    if not options.windows and not isMacos:
        parts.append(threading.Thread(target=linuxPart, args=(checks, linuxRuntimeDone, windowsDone, options.quick), daemon=True))
    else:
        linuxRuntimeDone.set()
    checks.step("every source file is built", checkSourcesBuilt)
    for thread in parts:
        thread.start()
    try:
        while any(thread.is_alive() for thread in parts):
            time.sleep(0.1)
    except KeyboardInterrupt:
        checks.stop()
        sys.exit("stopped")

    failed = [name for name, result in checks.results.items() if result in ("FAIL", "not run")]
    print(f"{'FAIL' if failed else 'pass':8} {duration(time.monotonic() - begin):>7}  total" + (f": {len(failed)} failed or not run" if failed else ""))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
