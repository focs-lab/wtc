#!/usr/bin/env python3
"""Runs the compiler over a list of small legal programs and checks each
verdict by running the program: see README.md.

  sweep.py                 every program
  sweep.py --quick         the part check-wtc runs, about a minute
  sweep.py NAME...         the programs whose name starts with NAME
"""
import argparse
import concurrent.futures as cf
import hashlib
import os
import re
import shlex
import subprocess
import sys
import tempfile

import programs

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
# The quick part: the programs listed here, one for each cause of a wrong
# verdict that was ever closed, and those with the smallest hash of this
# seed and their name, so that a new feature moves few others in or out.
SEED = "2026-12-23"
QUICK_SAMPLE = 14


def lines_of(path):
    """The names in a list file: one a line, `#` starts a comment."""
    with open(path) as f:
        return [n for n in (line.split("#")[0].strip() for line in f) if n]


def run(cmd, timeout=300, env=None):
    """(exit status, output); a run past its time is status 124."""
    try:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout, env=env)
        return p.returncode, p.stdout.decode(errors="replace")
    except subprocess.TimeoutExpired:
        return 124, "no end after %d s" % timeout


class Sweep:
    def __init__(self, args, work):
        self.args, self.work = args, work
        self.flags = ["-O1", "-I" + work]
        for name, text in (("sweep.hpp", programs.COMMON), ("other.cpp", programs.OTHER)):
            with open(os.path.join(work, name), "w") as f:
                f.write(text)
        if not args.tsan:
            # One for each layout of the queue.
            self.other = {}
            for define in ("", "-DWTC_CHECK"):
                self.other[define] = os.path.join(work, "other%s.o" % define)
                self.must([args.clangxx, "-std=c++17", "-I" + args.shim, *filter(None, [define]), *self.flags, "-c",
                           os.path.join(work, "other.cpp"), "-o", self.other[define]])

    @staticmethod
    def must(cmd):
        status, out = run(cmd)
        if status:
            sys.exit("sweep: %s\n%s" % (shlex.join(cmd), out))

    def check(self, program):
        """'right', or what is wrong with it: a word and the evidence."""
        name, text, mode, wanted, other = program
        base = os.path.join(self.work, re.sub(r"\W", "_", name))
        src, exe = base + ".cpp", base + ".exe"
        with open(src, "w") as f:
            f.write('#include "sweep.hpp"\n' + text)
        extra = [f for m in re.finditer(r"^// flags: (.*)$", text, re.M) for f in m[1].split()]
        if self.args.tsan:
            return self.legal(src, exe, extra, other)
        # Under WTC_CHECK a queue aborts when a second thread takes a side
        # its implementation has for one, or when a lent element is still
        # held at the next pop: the check does not wait for the race to do
        # harm. The guard it adds to a queue can change what the borrow
        # analysis says of one built while an element is held (`destroy`),
        # so those run as they are, and in a full sweep every program runs
        # both ways and must get the same tags.
        checked, plain = "-DWTC_CHECK", ""
        lends = name.startswith(("destroy/", "ordinary/replaced", "ordinary/answered"))
        variants = [plain] if lends else [checked] if self.args.quick else [checked, plain]
        tags = []
        for define in variants:
            cc = [*self.args.wtc_cc, *filter(None, [define]), *self.flags, *extra]
            others, env = [self.other[define]] if other is True else [], None
            if isinstance(other, str):
                with open(base + "_other.cpp", "w") as f:
                    f.write(other)
                own = [self.args.clangxx, "-std=c++17", "-I" + self.args.shim, *filter(None, [define]), *self.flags,
                       base + "_other.cpp", "-o"]
                if mode == "loaded":
                    lib = "sweep" + re.sub(r"\W", "", name)
                    self.must([*own, os.path.join(self.work, "lib%s.so" % lib), "-shared", "-fPIC", "-pthread"])
                    others, env = ["-l" + lib], {**os.environ, "WTC_CC_TEST_SYSDIR": self.work}
                else:
                    self.must([*own, base + "_other.o", "-c"])
                    others = [base + "_other.o"]
            if mode == "object":
                status, log = run([*cc, "-c", src, "-o", base + ".o"])
                if not status:
                    status, more = run([self.args.clangxx, base + ".o", *others, "-o", exe, "-pthread"])
                    log += more
            else:
                status, log = run([*cc, src, *others, "-o", exe], env=env)
            if status:
                return "does not build", log
            status, out = run([exe], timeout=self.args.timeout)
            os.remove(exe)
            if status:
                return "wrong", "exit status %d\n%s" % (status, out)
            tags.append(sorted(re.findall(r"rewritten to \w+|specialised at run time", log)))
            if wanted == "specialised" and "rewritten to spsc" not in log:
                return "not specialised", "\n".join(m for m in log.splitlines() if "remark: wtc:" in m)
        if tags[0] != tags[-1]:
            return "other tags under WTC_CHECK", "%s and %s" % (tags[0], tags[-1])
        return "right", ""

    def legal(self, src, exe, extra, other):
        """The program itself, on the general-purpose queue, with no WTC
        compiler: it must end well under ThreadSanitizer."""
        srcs = [src] + ([os.path.join(self.work, "other.cpp")] if other is True else [])
        if isinstance(other, str):
            srcs.append(src[:-4] + "_other.cpp")
            with open(srcs[-1], "w") as f:
                f.write(other)
        status, log = run([self.args.tsan, "-std=c++17", "-I" + self.args.shim, "-g", "-fsanitize=thread", *self.flags,
                           *extra, *srcs, "-o", exe, "-pthread", "-latomic"])
        if status:
            return "does not build", log
        # A thread nobody joins is legal.
        status, out = run([exe], timeout=10 * self.args.timeout, env={**os.environ, "TSAN_OPTIONS": "report_thread_leaks=0"})
        os.remove(exe)
        return ("right", "") if not status else ("wrong", "exit status %d\n%s" % (status, out[:2000]))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("names", nargs="*", metavar="NAME")
    p.add_argument("--quick", action="store_true", help="the part check-wtc runs")
    p.add_argument("--list", action="store_true", help="print the names and stop")
    p.add_argument("--tsan", metavar="CXX", help="check the programs instead of the compiler: build each with CXX and "
                   "ThreadSanitizer; none may fail")
    p.add_argument("--wtc-cc", type=shlex.split, default=[os.path.join(ROOT, "tools", "wtc-cc")],
                   help="the driver and its options (default: this tree's)")
    p.add_argument("--clangxx", default="/opt/llvm/bin/clang++", help="the pinned clang++ (default: %(default)s)")
    p.add_argument("--known", default=os.path.join(HERE, "known-failures.txt"), help="the list of known failures")
    p.add_argument("--work", help="keep the programs here (default: a temporary directory)")
    p.add_argument("--timeout", type=int, default=20, help="seconds a program may run (default: %(default)s)")
    p.add_argument("-j", type=int, default=min(8, os.cpu_count() or 1), help="programs at a time (default: %(default)s)")
    args = p.parse_args()
    # The headers have to be those the driver compiles with.
    args.shim = os.path.join(os.path.dirname(os.path.dirname(os.path.realpath(args.wtc_cc[0]))), "shim")

    todo = list(programs.programs())
    names = [t[0] for t in todo]
    known = set() if args.tsan else set(lines_of(args.known))
    quick = lines_of(os.path.join(HERE, "quick.txt"))
    if stale := sorted((known | set(quick)) - set(names)):
        sys.exit("sweep: no such program: " + ", ".join(stale))
    if args.quick:
        order = sorted(names, key=lambda n: hashlib.sha1((SEED + n).encode()).digest())
        chosen = set(quick) | set(order[:QUICK_SAMPLE])
        todo = [t for t in todo if t[0] in chosen]
    if args.names:
        todo = [t for t in todo if t[0].startswith(tuple(args.names))]
    if args.list:
        return print("\n".join(t[0] for t in todo))
    if not todo:
        sys.exit("sweep: no program to run")

    with tempfile.TemporaryDirectory() as tmp:
        if args.work:
            os.makedirs(args.work, exist_ok=True)
        sweep = Sweep(args, os.path.abspath(args.work or tmp))
        with cf.ThreadPoolExecutor(args.j) as pool:
            results = list(pool.map(sweep.check, todo))
    unexpected = 0
    for (name, *_), (word, evidence) in zip(todo, results):
        if word == "right" and name in known:
            unexpected += 1
            print("NOW RIGHT  %s: take it out of %s" % (name, os.path.basename(args.known)))
        elif word != "right" and name not in known:
            unexpected += 1
            print("FAILED     %s: %s\n    %s" % (name, word, evidence.strip().replace("\n", "\n    ")))
    failed = sum(word != "right" for word, _ in results)
    print("sweep: %d programs, %d right, %d known failures, %d unexpected"
          % (len(todo), len(todo) - failed, sum(t[0] in known and r[0] != "right" for t, r in zip(todo, results)), unexpected))
    sys.exit(unexpected != 0)


if __name__ == "__main__":
    main()
