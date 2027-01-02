"""Compile time, bob against C++ (docs/benchmarks.md "Compile time"). Generates the programs, compiles them with bobc,
clang-cl (the LLVM that bobc uses) and MSVC, checks that they compute the same, and prints the tables.

    python tools/bench/compileBench.py                          everything, about an hour and a half
    python tools/bench/compileBench.py --sizes=1000,10000 --runs=2 --only=unit,phases

Needs a release build of bob (bobc, diagnosticsBench) and Visual Studio. Generated files go to out/compileBench.
"""

import argparse
import ctypes
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import time
from ctypes import wintypes
from dataclasses import dataclass
from pathlib import Path

sys.dont_write_bytecode = True

import generateSources as sources  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
SECTIONS = ["unit", "phases", "modules", "chain", "files", "generics", "programs", "editor"]
LEVELS = ["-O0", "-O2"]
CL_LEVEL = {"-O0": "/Od", "-O2": "/O2"}
CPP_FLAGS = ["/nologo", "/c", "/EHsc", "/permissive-", "/std:c++latest", "/MT", "/DNDEBUG", "/bigobj"]
# In the order bobc runs them; -O0 has no LLVM optimization.
PHASES = dict.fromkeys(["parsing", "the core", "analysis", "compile-time code", "code generation", "checking the IR", "LLVM optimization", "machine code",
                        "writing the object", "link"], 0)
COMPILERS = ["bobc", "clang-cl", "MSVC"]
# A compile this long isn't warmed up or run every time: it's enough when two runs agree within 10%.
LONG_MS = 10000


class ProcessMemory(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD)] + [
        (name, ctypes.c_size_t)
        for name in ("PeakWorkingSetSize", "WorkingSetSize", "QuotaPeakPagedPoolUsage", "QuotaPagedPoolUsage", "QuotaPeakNonPagedPoolUsage",
                     "QuotaNonPagedPoolUsage", "PagefileUsage", "PeakPagefileUsage")
    ]


@dataclass
class Measured:
    ms: float
    peak: float
    output: str


class Failed(Exception):
    pass


def runOnce(command, env):
    start = time.perf_counter()
    process = subprocess.Popen([str(part) for part in command], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    output = process.communicate()[0].decode("utf-8", "replace")
    ms = (time.perf_counter() - start) * 1000
    memory = ProcessMemory()
    memory.cb = ctypes.sizeof(memory)
    ctypes.windll.psapi.GetProcessMemoryInfo(wintypes.HANDLE(int(process._handle)), ctypes.byref(memory), memory.cb)
    if process.returncode != 0:
        raise Failed(f"{command[0]} exited with {process.returncode}:\n{output[:3000]}")
    return Measured(ms, memory.PeakWorkingSetSize / 1048576, output)


def medianOf(measure, runs, time):
    """The median by time of `runs` measurements, after one that isn't counted; see LONG_MS."""
    results = [measure(0)]
    if time(results[0]) <= LONG_MS:
        results = [measure(i + 1) for i in range(runs)]
    else:
        while len(results) < 2 or (len(results) <= runs and not agree(results, time)):
            results.append(measure(len(results)))
        if len(results) == 2:
            return min(results, key=time)
    return sorted(results, key=time)[len(results) // 2]


def agree(results, time):
    times = sorted(time(result) for result in results)
    return any(second <= first * 1.1 for first, second in zip(times, times[1:]))


def table(headings, rows):
    lines = ["| " + " | ".join(headings) + " |", "|" + "---|" + "---:|" * (len(headings) - 1)]
    return "\n".join(lines + ["| " + " | ".join(str(cell) for cell in row) + " |" for row in rows]) + "\n"


def seconds(ms):
    return f"{ms:,.0f}" if ms >= 100 else f"{ms:.1f}"


def ratio(ms, other):
    return f"{ms / other:.2f}x"


class Bench:
    def __init__(self, options):
        self.options = options
        self.bin = Path(options.bin).resolve()
        self.work = Path(options.work).resolve()
        self.bobc = self.bin / "bobc.exe"
        self.env = self.visualStudio()
        self.llvm = Path(options.llvm) if options.llvm else self.llvmRoot()
        self.clang = self.llvm / "bin" / "clang-cl.exe"
        self.lldLink = self.llvm / "bin" / "lld-link.exe"
        if not self.lldLink.exists():
            self.lldLink = Path(shutil.which("lld-link", path=self.env["PATH"]) or "lld-link")
        self.sections = []
        self.measuredPhases = {}

    def visualStudio(self):
        """This process's environment after VsDevCmd.bat, so cl, link, ninja and the headers are found."""
        where = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
        root = subprocess.run([str(where), "-latest", "-products", "*", "-property", "installationPath"], capture_output=True, text=True,
                              check=True).stdout.strip()
        command = f'"{root}\\Common7\\Tools\\VsDevCmd.bat" -arch=x64 >nul && set'
        text = subprocess.run(f'cmd /s /c "{command}"', capture_output=True, text=True, check=True).stdout
        return dict(line.split("=", 1) for line in text.splitlines() if "=" in line)

    def llvmRoot(self):
        for line in (self.bin.parent / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
            if line.startswith("LLVM_DIR:"):
                return Path(line.split("=", 1)[1]).parents[2]
        raise Failed("no LLVM_DIR in the build's CMakeCache.txt; pass --llvm=<folder>")

    def tool(self, name):
        return shutil.which(name, path=self.env["PATH"]) or name

    def run(self, command):
        return runOnce(command, self.env)

    def median(self, command, before=None):
        def measure(i):
            if before is not None:
                before(i)
            return self.run(command)

        return medianOf(measure, self.options.runs, lambda result: result.ms)

    def takingTurns(self, commands):
        """Medians of several commands that take turns, so a busy moment doesn't fall on one of them."""
        results = {name: [] for name in commands}
        for i in range(self.options.runs + 1):
            for name, command in commands.items():
                found = results[name]
                if len(found) >= 2 and found[0].ms > LONG_MS and agree(found, lambda result: result.ms):
                    continue
                result = self.run(command)
                if i > 0 or result.ms > LONG_MS:
                    found.append(result)
        return {name: sorted(found, key=lambda result: result.ms)[len(found) // 2] for name, found in results.items()}

    def compileCommands(self, bob, cpp, level, folder):
        flags = CPP_FLAGS + [CL_LEVEL[level]]
        return {
            "bobc": [self.bobc, level, "-c", bob, "-o", folder / f"bob{level}.obj"],
            "clang-cl": [self.clang, *flags, cpp, f"/Fo{folder / f'clang{level}.obj'}"],
            "MSVC": [self.tool("cl"), *flags, cpp, f"/Fo{folder / f'msvc{level}.obj'}"],
        }

    def linkCommands(self, level, folder):
        return {
            "clang-cl": [self.lldLink, "/nologo", folder / f"clang{level}.obj", f"/out:{folder / f'clang{level}.exe'}"],
            "MSVC": [self.tool("link"), "/nologo", folder / f"msvc{level}.obj", f"/out:{folder / f'msvc{level}.exe'}"],
        }

    def checkSame(self, what, programs):
        exits = {str(program): subprocess.run([str(program)], check=False).returncode for program in programs}
        if len(set(exits.values())) != 1:
            raise Failed(f"{what}: the programs don't compute the same: {exits}")

    def phases(self, command):
        """bobc's own times, from --time-phases: name -> ms, in order."""
        result = self.run(command + ["--time-phases"])
        times = {match[1]: float(match[2]) for match in re.finditer(r"^  ([a-zA-Z ,'-]+?) +([0-9.]+) ms", result.output, re.M)}
        total = times.pop("total")
        return PHASES | times | {"process start and end": result.ms - total, "total": result.ms}

    def bobPhases(self, size, level):
        """Compiling and linking unit<size>, measured once for the link's table and the phases'."""
        if (size, level) not in self.measuredPhases:
            folder = self.work / f"unit{size}"
            command = [self.bobc, level, folder / "unit.bob", "-o", folder / f"bob{level}.exe"]
            self.measuredPhases[size, level] = self.middle(lambda: self.phases(command))
        return self.measuredPhases[size, level]

    def add(self, title, body):
        text = f"### {title}\n\n{body}"
        self.sections.append(text)
        print(text, flush=True)

    # -----------------------------------------------------------------------

    def unit(self):
        rows, links = [], []
        for size in self.options.sizes:
            folder = self.work / f"unit{size}"
            bobLines, cppLines = sources.writeUnit(folder, size)
            for level in LEVELS:
                found = self.takingTurns(self.compileCommands(folder / "unit.bob", folder / "unit.cpp", level, folder))
                perLine = {name: result.ms / ((bobLines if name == "bobc" else cppLines) / 1000) for name, result in found.items()}
                rows.append([f"{bobLines:,} / {cppLines:,}", level] + [seconds(found[name].ms) for name in COMPILERS] +
                            [ratio(found["bobc"].ms, found[name].ms) for name in COMPILERS[1:]] +
                            [f"{perLine[name]:.1f}" for name in COMPILERS] + [f"{found[name].peak:.0f}" for name in COMPILERS])
                program = folder / f"bob{level}.exe"
                bobLink = self.bobPhases(size, level)["link"]
                linked = self.takingTurns(self.linkCommands(level, folder))
                links.append([f"{bobLines:,}", level, f"{bobLink:.1f}"] + [f"{linked[name].ms:.1f}" for name in COMPILERS[1:]] +
                             [f"{(folder / f'{name}{level}.exe').stat().st_size / 1024:,.0f}" for name in ("bob", "clang", "msvc")])
                self.checkSame(f"unit of {size}", [program, folder / f"clang{level}.exe", folder / f"msvc{level}.exe"])
        self.add("One unit, compile only (ms)", table(
            ["lines (bob / C++)", "level", *COMPILERS, "bob / clang-cl", "bob / MSVC", *[f"{name} per 1k lines" for name in COMPILERS],
             *[f"{name} peak MB" for name in COMPILERS]], rows))
        self.add("The link (ms)", table(["bob lines", "level", "bobc (lld-link)", "clang-cl (lld-link)", "MSVC (link)", "bob KB", "clang-cl KB",
                                         "MSVC KB"], links))

    def timePhases(self):
        bobTimes, clangTimes = {}, {}
        columns = []
        for size in self.options.sizes:
            folder = self.work / f"unit{size}"
            sources.writeUnit(folder, size)
            for level in LEVELS:
                column = f"{size:,} {level}"
                columns.append(column)
                commands = self.compileCommands(folder / "unit.bob", folder / "unit.cpp", level, folder)
                bobTimes[column] = self.bobPhases(size, level)
                clangTimes[column] = self.middle(lambda: self.clangTrace(commands["clang-cl"], folder / f"clang{level}.json"))
        for title, times in (("Where bobc's time goes, link included (ms)", bobTimes), ("Where clang-cl's time goes, without a link (`-ftime-trace`, ms)", clangTimes)):
            names = list(dict.fromkeys(name for column in columns for name in times[column]))
            self.add(title, table(["phase", *columns], [[name] + [f"{times[column].get(name, 0):.1f}" for column in columns] for name in names]))

    def middle(self, measure):
        """The median of each phase."""
        runs = [measure()]
        while len(runs) < self.options.runs:
            if len(runs) >= 2 and runs[0]["total"] > LONG_MS and agree(runs, lambda run: run["total"]):
                break
            runs.append(measure())
        names = list(dict.fromkeys(name for run in runs for name in run))
        return {name: statistics.median(run.get(name, 0) for run in runs) for name in names}

    def clangTrace(self, command, trace):
        result = self.run([*command, "/clang:-ftime-trace"])
        events = json.loads(trace.read_text(encoding="utf-8"))["traceEvents"]
        totals = {event["name"][len("Total "):]: event["dur"] / 1000 for event in events if event["name"].startswith("Total ")}
        headers = self.systemHeaders(events)
        frontend, optimizer, passes = (totals.get(name, 0) for name in ("Frontend", "Optimizer", "CodeGenPasses"))
        return {
            "standard headers": headers,
            "the rest of the front end, with IR generation": frontend - headers,
            "LLVM optimization": optimizer,
            "machine code": passes,
            "process start and end, the trace": result.ms - frontend - optimizer - passes,
            "total": result.ms,
        }

    def systemHeaders(self, events):
        """Milliseconds inside the headers that aren't the program's own, each counted once with what it includes."""
        open_, total, outside = [], 0, 0
        for event in sorted((e for e in events if e["name"] == "Source"), key=lambda e: e["ts"]):
            if event["ph"] == "b":
                own = Path(event["args"]["detail"]).resolve().is_relative_to(self.work)
                if not own and outside == 0:
                    started = event["ts"]
                outside += not own
                open_.append(own)
            elif open_ and not open_.pop():
                outside -= 1
                if outside == 0:
                    total += event["ts"] - started
        return total / 1000

    # -----------------------------------------------------------------------

    def ninjaFile(self, sources, folder, compiler, level, precompiled=None):
        """Header dependencies come from the compiler (/showIncludes), as in a real build. `precompiled` makes common.pch."""
        folder.mkdir(parents=True, exist_ok=True)
        compile = " ".join([f'"{compiler}"', "/showIncludes", *CPP_FLAGS, CL_LEVEL[level], "$pch", "$in", "/Fo$out"])
        link = f'"{self.lldLink if compiler == self.clang else self.tool("link")}" /nologo @$out.rsp /out:$out'
        lines = ["rule cc", f"  command = {compile}", "  deps = msvc", "rule link", f"  command = {link}", "  rspfile = $out.rsp",
                 "  rspfile_content = $in", ""]
        objects = []

        def compile_(source, needs="", flags=""):
            objects.append(f"{source.stem}.obj")
            lines.extend([f"build {source.stem}.obj: cc {str(source).replace(':', '$:')}{needs}", f"  pch = {flags}"])

        if precompiled is not None:
            compile_(precompiled, flags="/Yccommon.h /Fpcommon.pch")
        for source in sources:
            compile_(source, *((" | common.obj", "/Yucommon.h /Fpcommon.pch") if precompiled is not None else ()))
        lines += [f"build app.exe: link {' '.join(objects)}", "default app.exe", ""]
        (folder / "build.ninja").write_text("\n".join(lines), encoding="utf-8")

    def modules(self):
        rows = []
        for size in self.options.sizes:
            folder = self.work / f"modules{size}"
            shutil.rmtree(folder, ignore_errors=True)
            tree = sources.writeModules(folder, sources.classesFor(size))
            for level in LEVELS:
                times = self.moduleBuilds(tree, folder, level)
                for what in ("clean", "body", "interface"):
                    found = times[what]
                    cells = [f"{seconds(found[name][0])} ({found[name][1]})" for name in COMPILERS]
                    label = {"clean": "everything", "body": "one body changed", "interface": "one interface changed"}[what]
                    rows.append([f"{size:,} in {tree.modules}", level, label, *cells] +
                                [ratio(found["bobc"][0], found[name][0]) for name in COMPILERS[1:]])
        self.add(f"Modules, link included, {os.cpu_count()} at once (ms, and units compiled)",
                 table(["lines, units", "level", "build", *COMPILERS, "bob / clang-cl", "bob / MSVC"], rows))

    def chain(self):
        """The least that can be built at once: each module imports the one before it."""
        rows = []
        for size in self.options.sizes:
            folder = self.work / f"chain{size}"
            shutil.rmtree(folder, ignore_errors=True)
            tree = sources.writeModules(folder, sources.classesFor(size), chained=True)
            for level in LEVELS:
                found = self.moduleBuilds(tree, folder, level, changes=False)["clean"]
                rows.append([f"{size:,} in {tree.modules}", level, *(seconds(found[name][0]) for name in COMPILERS)] +
                            [ratio(found["bobc"][0], found[name][0]) for name in COMPILERS[1:]])
        self.add("Modules that each import the one before, everything built (ms)",
                 table(["lines, units", "level", *COMPILERS, "bob / clang-cl", "bob / MSVC"], rows))

    def moduleBuilds(self, tree, folder, level, changes=True):
        times = {"clean": {}, "body": {}, "interface": {}}
        bobOut = folder / f"bobOut{level}"
        make = [self.bobc, "--make", "-v", level, f"--unit-output-dir={bobOut}", tree.bobApp, "-o", bobOut / "app.exe"]
        cpp = {"clang-cl": (self.clang, folder / f"clang{level}"), "MSVC": (self.tool("cl"), folder / f"msvc{level}")}
        builds = {"bobc": (make, bobOut, tree.bobShared, tree.bobShared)}
        for name, (compiler, out) in cpp.items():
            self.ninjaFile(tree.cppSources, out, compiler, level)
            builds[name] = ([self.tool("ninja"), "-C", out], out, tree.cppSharedSource, tree.cppSharedHeader)
        for name, (command, out, bodyFile, interfaceFile) in builds.items():
            for what, found in self.timeBuilds(command, out, bodyFile, interfaceFile, name == "bobc", changes).items():
                times[what][name] = found
        self.checkSame(f"modules at {level}", [out / "app.exe" for _, out, _, _ in builds.values()])
        return times

    def timeBuilds(self, command, out, bodyFile, interfaceFile, isBob, changes=True):
        """What was built -> (ms, units compiled): everything, then after a change to each file."""
        def compiled(result):
            # ninja counts the link as a step.
            if isBob:
                return len(re.findall(r"^bobc: compiling ", result.output, re.M))
            return len(re.findall(r"^\[\d+/\d+\]", result.output, re.M)) - 1

        def clean(_):
            for file in out.glob("*"):
                if file.name != "build.ninja":
                    file.unlink()

        out.mkdir(parents=True, exist_ok=True)
        result = self.median(command, before=clean)
        times = {"clean": (result.ms, compiled(result))}
        for what, file, change in () if not changes else (("body", bodyFile, sources.changeBody), ("interface", interfaceFile, sources.changeInterface)):
            original = file.read_text(encoding="utf-8")
            result = self.median(command, before=lambda i: file.write_text(change(original, i + 2), encoding="utf-8", newline="\n"))
            times[what] = (result.ms, compiled(result))
            file.write_text(original, encoding="utf-8", newline="\n")
            self.run(command)
        return times

    def files(self):
        """The program in the files that real projects have."""
        for size in self.options.sizes:
            folder = self.work / f"files{size}"
            shutil.rmtree(folder, ignore_errors=True)
            layouts = sources.writeFiles(folder, size)
            rows = {}
            for level in LEVELS:
                programs = []
                for layout, tree in layouts.items():
                    isBob = not tree.sources
                    for name, compiler in {"bobc": self.bobc}.items() if isBob else {"clang-cl": self.clang, "MSVC": self.tool("cl")}.items():
                        out = tree.main.parent / f"{name}{level}"
                        command = [self.tool("ninja"), "-C", out]
                        if isBob:
                            command = [self.bobc, "--make", "-v", level, f"--unit-output-dir={out}", tree.main, "-o", out / "app.exe"]
                        else:
                            self.ninjaFile(tree.sources, out, compiler, level, tree.precompiled)
                        times = self.timeBuilds(command, out, tree.bodyFile, tree.interfaceFile, isBob)
                        rows.setdefault((layout, name), [f"{layout}: {name}", f"{tree.lines:,}"]).extend(f"{seconds(ms)} ({units})" for ms, units in times.values())
                        programs.append(out / "app.exe")
                self.checkSame(f"files at {level}", programs)
            self.add(f"{size:,} lines in the files of real projects, link included, {os.cpu_count()} at once (ms, and units compiled)", table(
                ["layout", "lines", *[f"{what} {level}" for level in LEVELS for what in ("everything", "one body", "one interface")]], rows.values()))

    # -----------------------------------------------------------------------

    def generics(self):
        folder = self.work / "generics"
        bobLines, cppLines = sources.writeGenerics(folder)
        rows = []
        for level in LEVELS:
            found = self.takingTurns(self.compileCommands(folder / "generics.bob", folder / "generics.cpp", level, folder))
            rows.append([level] + [seconds(found[name].ms) for name in COMPILERS] + [ratio(found["bobc"].ms, found[name].ms) for name in COMPILERS[1:]] +
                        [f"{found[name].peak:.0f}" for name in COMPILERS])
            self.run([self.bobc, level, folder / "generics.bob", "-o", folder / f"bob{level}.exe"])
            for command in self.linkCommands(level, folder).values():
                self.run(command)
            self.checkSame("generics", [folder / f"{name}{level}.exe" for name in ("bob", "clang", "msvc")])
        self.add(f"A generic container with {sources.GENERIC_TYPES} element types, compile only (ms; {bobLines} lines of bob, {cppLines} of C++)",
                 table(["level", *COMPILERS, "bob / clang-cl", "bob / MSVC", *[f"{name} peak MB" for name in COMPILERS]], rows))

    def programs(self):
        folder = self.work / "programs"
        folder.mkdir(parents=True, exist_ok=True)
        rows = []
        totals = {(level, name): 0.0 for level in LEVELS for name in COMPILERS}
        for bob in sorted((ROOT / "bench/programs").glob("*.bob")):
            counterparts = sorted((ROOT / "bench/cpp").glob(f"{bob.name.split('.')[0]}.*cpp"))
            if not counterparts:
                continue
            row = [f"{bob.stem} / {counterparts[0].stem}"]
            for level in LEVELS:
                found = self.takingTurns(self.compileCommands(bob, counterparts[0], level, folder))
                row += [seconds(found[name].ms) for name in COMPILERS]
                for name in COMPILERS:
                    totals[level, name] += found[name].ms
            rows.append(row)
        rows.append(["**all**"] + [seconds(totals[level, name]) for level in LEVELS for name in COMPILERS])
        self.add("The programs of bench/, compile only (ms)", table(["bob / C++", *[f"{name} {level}" for level in LEVELS for name in COMPILERS]], rows))

    def editor(self):
        harness = self.bin / "diagnosticsBench.exe"
        resources = sorted((self.llvm / "lib/clang").glob("*"))[-1]
        arguments = ["-xc++", "-std=c++23", "--target=x86_64-pc-windows-msvc", "-fms-compatibility", "-fms-extensions", f"-resource-dir={resources}"]
        rows = []
        for size in self.options.sizes:
            folder = self.work / f"unit{size}"
            bobLines, cppLines = sources.writeUnit(folder, size)
            cells = {}
            for name, command in (("bob", [harness, "bob", folder / "unit.bob"]), ("clang", [harness, "clang", folder / "unit.cpp", *arguments])):
                runs = []
                for _ in range(self.options.runs):
                    first, edit, problems, peak = (float(part) for part in self.run(command).output.split()[-4:])
                    if problems != 0:
                        raise Failed(f"diagnosticsBench {name}: {problems:.0f} problems in a correct file")
                    runs.append((first, edit, peak))
                cells[name] = [statistics.median(run[i] for run in runs) for i in range(3)]
            bob, clang = cells["bob"], cells["clang"]
            rows.append([f"{bobLines:,} / {cppLines:,}", seconds(bob[0]), seconds(clang[0]), ratio(bob[0], clang[0]), seconds(bob[1]), seconds(clang[1]),
                         ratio(bob[1], clang[1]), f"{bob[2]:.0f}", f"{clang[2]:.0f}"])
        self.add("In an editor: from a file's text to its problems (ms)", table(
            ["lines (bob / C++)", "opened: bob::tooling", "opened: libclang", "bob / libclang", "after an edit: bob::tooling", "after an edit: libclang",
             "bob / libclang", "bob peak MB", "libclang peak MB"], rows))

    def versions(self):
        bobc = self.run([self.bobc, "--version"]).output.split("\n")
        clang = self.run([self.clang, "--version"]).output.split("\n")[0].strip()
        cl = subprocess.run([self.tool("cl")], env=self.env, capture_output=True, text=True, check=False).stderr.split("\n")[0].strip()
        return f"- {bobc[0].strip()} ({bobc[1].strip()})\n- {clang}\n- {cl}\n- {self.options.runs} runs and one uncounted, median; seed {sources.SEED}\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bin", default=ROOT / "out/build/x64-release/bin", help="folder with bobc.exe and diagnosticsBench.exe")
    parser.add_argument("--llvm", help="the LLVM that has clang-cl (default: the one bob was built with)")
    parser.add_argument("--work", default=ROOT / "out/compileBench", help="where generated files go")
    parser.add_argument("--sizes", default="1000,10000,100000", help="lines of bob, comma separated")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--only", default=",".join(SECTIONS), help="sections: " + ", ".join(SECTIONS))
    parser.add_argument("--markdown", help="also write the tables to this file")
    options = parser.parse_args()
    options.sizes = [int(size) for size in options.sizes.split(",")]
    chosen = options.only.split(",")
    if unknown := set(chosen) - set(SECTIONS):
        parser.error(f"no such section: {', '.join(sorted(unknown))}")
    try:
        bench = Bench(options)
        versions = bench.versions()
        print(versions)
        steps = {"unit": bench.unit, "phases": bench.timePhases, "modules": bench.modules, "chain": bench.chain, "files": bench.files, "generics": bench.generics, "programs": bench.programs,
                 "editor": bench.editor}
        for name in SECTIONS:
            if name in chosen:
                steps[name]()
    except (Failed, subprocess.CalledProcessError, OSError) as error:
        print(f"compileBench: {error}", file=sys.stderr)
        return 1
    if options.markdown:
        Path(options.markdown).write_text(versions + "\n" + "\n".join(bench.sections), encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
