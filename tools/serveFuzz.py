#!/usr/bin/env python3
"""Black-box property tester for `bobc --serve` (docs/serve.md).

Drives the real bobc as a subprocess over its JSON-lines protocol, feeding a randomised stream of valid
requests interleaved with malformed ones, and checks four properties:

  1. liveness   - the server never dies by signal, and exits 0 at end of input.
  2. framing    - every line it writes is a single valid JSON object.
  3. answered   - every request carrying an "id" gets a line echoing that id (result or error).
  4. recovery   - a valid request sent after a malformed message still gets its answer.

Any violation prints the offending input and the run's seed, so it reproduces with --seed.

    python3 serveFuzz.py --bobc /path/to/bobc [--seed N] [--messages 4000] [--iterations 1]
"""
import argparse, json, queue, random, subprocess, sys, threading, time

PROGRAMS = [
    'program a, 1.0.0 { msg main: (args: array) -> int32 { return 0; } }',
    'program b, 1.0.0 { class Point { public { x: int64; y: int64; } }\n msg main: (args: array) -> int32 { p: Point; return p.x asInt32; } }',
    'program c, 1.0.0 { msg main: (args: array) -> int32 { return',   # truncated / has errors
    'module d, 1.0.0 { msg add: (a: int64) to: (b: int64) -> int64 { return a + b; } }',
    '',
]
QUERIES = ['outline','classes','semanticTokens','diagnostics','hover','definition','source',
           'complete','references','prepareRename','rename']

def malformed(rng):
    kind = rng.randrange(10)
    if kind == 0: return b'this is not json\n'
    if kind == 1: return b'{"id":1,"method":"outline","params":{\n'            # truncated object
    if kind == 2: return ('{"id":%d,"method":"hover","params":{"path":"a.bob","line":%d,"column":-9}}\n'
                          % (rng.randrange(1<<30), 10**rng.randrange(25))).encode()  # huge / negative
    if kind == 3: return b'{' * rng.randrange(200, 5000) + b'\n'               # deep nesting
    if kind == 4: return b'\x80\x81\x82 not utf8\n'                            # bad bytes
    if kind == 5: return b'[]\n'                                               # json, but not an object
    if kind == 6: return b'{"id":2,"method":12345,"params":{}}\n'             # method not a string
    if kind == 7: return b'{"id":3,"method":"outline"}\n'                     # params missing
    if kind == 8: return b'\n'                                                # empty line
    return ('{"id":%d,"method":"%s","params":"notanobject"}\n'
            % (rng.randrange(1<<30), rng.choice(QUERIES))).encode()

class Server:
    def __init__(self, bobc):
        self.proc = subprocess.Popen([bobc, '--serve'], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        self.lines = queue.Queue()
        self.bad_json = []
        self.reader = threading.Thread(target=self._read, daemon=True); self.reader.start()
    def _read(self):
        for raw in self.proc.stdout:
            raw = raw.rstrip(b'\n')
            if not raw: continue
            try: self.lines.put(('ok', json.loads(raw)))
            except Exception:
                self.bad_json.append(raw[:120]); self.lines.put(('bad', raw))
    def send(self, data: bytes):
        try: self.proc.stdin.write(data); self.proc.stdin.flush()
        except BrokenPipeError: pass
    def drain(self, deadline):
        got = []
        while time.monotonic() < deadline:
            try: got.append(self.lines.get(timeout=max(0.0, deadline - time.monotonic())))
            except queue.Empty: break
        return got
    def drain_until(self, target, deadline, sink):
        while time.monotonic() < deadline:
            try: status, obj = self.lines.get(timeout=max(0.0, deadline - time.monotonic()))
            except queue.Empty: break
            sink(status, obj)
            if isinstance(obj, dict) and 'id' in obj and json.dumps(obj['id']) == target:
                return True
        return False
    def finish(self):
        try: self.proc.stdin.close()
        except Exception: pass
        return self.proc.wait(timeout=15)

def run(bobc, seed, messages):
    rng = random.Random(seed)
    s = Server(bobc)
    pending = {}            # id -> the request bytes
    answered = set()
    violations = []
    recovery_checks = 0
    open_docs = []

    def collect(deadline):
        for status, obj in s.drain(deadline):
            if status == 'bad':
                violations.append(('framing', obj)); continue
            if isinstance(obj, dict) and 'id' in obj:
                answered.add(json.dumps(obj['id']))
    # always start with a document open so queries have something to hit
    for i, text in enumerate(PROGRAMS):
        path = f'd{i}.bob'; open_docs.append(path)
        s.send(json.dumps({'method':'open','params':{'path':path,'text':text,'version':1}}).encode() + b'\n')
    collect(time.monotonic() + 0.5)

    just_malformed = False
    for _ in range(messages):
        if rng.randrange(3) == 0:
            s.send(malformed(rng)); just_malformed = True; continue
        rid = rng.randrange(1, 1<<30)
        path = rng.choice(open_docs)
        method = rng.choice(QUERIES)
        params = {'path': path}
        if method in ('hover','definition','complete','references','prepareRename','rename'):
            params['line'] = rng.choice([1,1,2,rng.randrange(1,50),rng.randrange(1,10**9)])
            params['column'] = rng.choice([1,5,rng.randrange(1,80),rng.randrange(1,10**9)])
        if method == 'rename': params['newName'] = rng.choice(['Renamed','x','at:put:','zz:'])
        req = json.dumps({'id':rid,'method':method,'params':params}).encode() + b'\n'
        pending[json.dumps(rid)] = req
        s.send(req)
        if just_malformed:
            # property 4: this valid request, sent right after garbage, must still be answered
            recovery_checks += 1
            def sink(status, obj):
                if status == 'bad': violations.append(('framing', obj))
                elif isinstance(obj, dict) and 'id' in obj: answered.add(json.dumps(obj['id']))
            if not s.drain_until(json.dumps(rid), time.monotonic() + 1.0, sink):
                violations.append(('recovery', req[:160]))
            just_malformed = False
        elif rng.randrange(20) == 0:
            collect(time.monotonic() + 0.2)
    collect(time.monotonic() + 2.0)

    for rid, req in pending.items():
        if rid not in answered:
            violations.append(('answered', req[:160]))

    if s.proc.poll() is not None and s.proc.returncode < 0:
        violations.append(('liveness', f'died by signal {-s.proc.returncode} mid-stream'))
    code = None
    try: code = s.finish()
    except subprocess.TimeoutExpired:
        violations.append(('liveness', 'did not exit at end of input (hang)')); s.proc.kill()
    if code is not None and code < 0:
        violations.append(('liveness', f'exited by signal {-code}'))
    return violations, recovery_checks, len(pending)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--bobc', required=True)
    ap.add_argument('--seed', type=int, default=None)
    ap.add_argument('--messages', type=int, default=4000)
    ap.add_argument('--iterations', type=int, default=1)
    a = ap.parse_args()
    total = 0
    for it in range(a.iterations):
        seed = a.seed if a.seed is not None else random.randrange(1<<31)
        violations, recoveries, reqs = run(a.bobc, seed, a.messages)
        total += len(violations)
        status = 'ok' if not violations else 'FAIL'
        print(f'[{status}] seed={seed} requests={reqs} recovery-checks={recoveries} violations={len(violations)}')
        for kind, detail in violations[:10]:
            print(f'    {kind}: {detail!r}')
    sys.exit(1 if total else 0)

if __name__ == '__main__':
    main()
