#!/usr/bin/env python3
"""Runs every program in tests/cases on both engines and compares the result with its .expected file.

    python tests/run_tests.py                       run everything
    python tests/run_tests.py switch static         only tests whose name contains one of these words
    python tests/run_tests.py --exe path\\to\\mylang.exe   use a specific build (e.g. a sanitizer build)
    python tests/run_tests.py --engine vm           only the VM (or: tree)
    python tests/run_tests.py --update              rewrite the .expected files from what the engines print now

Each tests/cases/NAME.mylang has a NAME.expected next to it. The file is a list of sections, each starting with a
line "== <what>" followed by the expected text:

    == stdout          what the program must print to stdout
    == stderr          what it must print to stderr
    == exit 70         the exit code (0 when there is no "exit" section)
    == vm stdout       the same, but only for the VM (an engine name, "tree" or "vm", may come first)

A section for both engines applies to each engine unless that engine has its own section of the same kind. A kind with no
section at all must be empty (stdout, stderr) or 0 (exit). Line endings (CRLF or LF) do not matter.

Exit code: 0 if every test passed, 1 if any failed, 2 if the program could not be run at all.
"""
import argparse
import difflib
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
CASES = os.path.join(HERE, "cases")
ENGINES = ("tree", "vm")
KINDS = ("stdout", "stderr", "exit")
TIMEOUT_SECONDS = 60


def find_exe(explicit):
    if explicit:
        return explicit if os.path.isfile(explicit) else None
    names = ("mylang.exe", "mylang")
    for folder in (ROOT, os.path.join(ROOT, "build", "Release"), os.path.join(ROOT, "build", "Debug"), os.path.join(ROOT, "build")):
        for name in names:
            candidate = os.path.join(folder, name)
            if os.path.isfile(candidate):
                return candidate
    return None


def normalize(text):
    return text.replace("\r\n", "\n")


def run_program(exe, engine, script):
    command = [exe] + (["--vm"] if engine == "vm" else []) + [script]
    try:
        done = subprocess.run(command, cwd=CASES, stdin=subprocess.DEVNULL, capture_output=True, timeout=TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired:
        return {"stdout": "", "stderr": "<timed out after %d seconds>\n" % TIMEOUT_SECONDS, "exit": "timeout"}
    return {
        "stdout": normalize(done.stdout.decode("utf-8", errors="replace")),
        "stderr": normalize(done.stderr.decode("utf-8", errors="replace")),
        "exit": str(done.returncode),
    }


def parse_expected(path):
    """Returns {(engine or None, kind): text}. A missing file is an empty result (everything empty, exit 0)."""
    sections = {}
    if not os.path.isfile(path):
        return sections
    with open(path, encoding="utf-8", newline="") as handle:
        lines = normalize(handle.read()).split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    key = None
    body = []

    def finish():
        if key is not None:
            sections[key] = "".join(line + "\n" for line in body)

    for line in lines:
        if line.startswith("== "):
            finish()
            words = line[3:].split()
            engine = None
            if words and words[0] in ENGINES:
                engine = words.pop(0)
            if not words or words[0] not in KINDS:
                raise SystemExit("%s: unknown section header %r" % (path, line))
            kind = words[0]
            key = (engine, kind)
            body = []
            if kind == "exit":
                # "== exit 70": the code is on the header line, there is no body
                sections[key] = (words[1] if len(words) > 1 else "0")
                key = None
        elif key is not None:
            body.append(line)
    finish()
    return sections


def expected_for(sections, engine, kind):
    for key in ((engine, kind), (None, kind)):
        if key in sections:
            return sections[key]
    return "0" if kind == "exit" else ""


def format_expected(results):
    """Writes the .expected text for the two engines' results, sharing sections where they agree."""
    out = []

    def emit(engine, kind, value):
        prefix = "%s " % engine if engine else ""
        if kind == "exit":
            out.append("== %sexit %s\n" % (prefix, value))
        else:
            out.append("== %s%s\n%s" % (prefix, kind, value))

    tree, vm = results["tree"], results["vm"]
    for kind in KINDS:
        default = "0" if kind == "exit" else ""
        if tree[kind] == vm[kind]:
            if tree[kind] != default:
                emit(None, kind, tree[kind])
        else:
            # The engines disagree (a syntax error, say): write each engine's own section. A section with the default value
            # (empty text, exit 0) is left out, and since no shared section exists for this kind, that engine gets the default.
            if tree[kind] != default:
                emit("tree", kind, tree[kind])
            if vm[kind] != default:
                emit("vm", kind, vm[kind])
    return "".join(out)


def show_diff(kind, expected, actual):
    lines = list(difflib.unified_diff(expected.splitlines(), actual.splitlines(), "expected " + kind, "actual " + kind, lineterm="", n=2))
    for line in lines[:24]:
        print("      " + line)
    if len(lines) > 24:
        print("      ... (%d more lines)" % (len(lines) - 24))


def main():
    parser = argparse.ArgumentParser(description="Run the mylang tests on the tree-walker and the VM.")
    parser.add_argument("words", nargs="*", help="only run tests whose name contains one of these")
    parser.add_argument("--exe", help="the mylang executable to test (default: look in the repo root and build/)")
    parser.add_argument("--engine", choices=("tree", "vm", "both"), default="both")
    parser.add_argument("--update", action="store_true", help="rewrite the .expected files from the current output")
    args = parser.parse_args()

    exe = find_exe(args.exe)
    if not exe:
        print("Cannot find the mylang executable. Build it first, or pass --exe PATH.", file=sys.stderr)
        return 2
    exe = os.path.abspath(exe)

    names = sorted(f[:-len(".mylang")] for f in os.listdir(CASES) if f.endswith(".mylang"))
    if args.words:
        names = [n for n in names if any(w in n for w in args.words)]
    if not names:
        print("No tests match.", file=sys.stderr)
        return 2
    engines = ENGINES if args.engine == "both" else (args.engine,)

    print("Testing %s" % exe)
    failures = 0
    for name in names:
        script = name + ".mylang"
        expected_path = os.path.join(CASES, name + ".expected")
        if args.update:
            if args.engine != "both":
                print("--update needs both engines (the .expected file covers both).", file=sys.stderr)
                return 2
            results = {engine: run_program(exe, engine, script) for engine in ENGINES}
            text = format_expected(results)
            with open(expected_path, "w", encoding="utf-8", newline="\n") as handle:
                handle.write(text)
            print("updated  %s" % name)
            continue

        sections = parse_expected(expected_path)
        problems = []
        for engine in engines:
            actual = run_program(exe, engine, script)
            for kind in KINDS:
                want = expected_for(sections, engine, kind)
                if actual[kind] != want:
                    problems.append((engine, kind, want, actual[kind]))
        if not problems:
            print("PASS     %s" % name)
        else:
            failures += 1
            print("FAIL     %s" % name)
            for engine, kind, want, got in problems:
                print("    [%s] %s differs" % (engine, kind))
                if kind == "exit":
                    print("      expected %s, got %s" % (want, got))
                else:
                    show_diff(kind, want, got)

    if args.update:
        print("Review the changes with `git diff tests/` before committing them.")
        return 0
    print()
    if failures:
        print("%d of %d tests FAILED" % (failures, len(names)))
        return 1
    print("all %d tests passed" % len(names))
    return 0


if __name__ == "__main__":
    sys.exit(main())
