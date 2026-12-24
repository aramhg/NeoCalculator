#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Runs the .numos scripts in the emulator, several at a time.

    run_scripts.py EMULATOR [--neo EMULATOR_WITH_NEOLANGUAGE] [-j N] [NAME ...]

A script passes when the emulator reaches its last line and returns 0. A comment
line in the script changes that:

    # runner: must fail    a control that asserts something false (exit code 4)
    # runner: neo          needs the emulator with NeoLanguage, --neo
    # runner: Calculation  a part of another test, starts inside Calculation

Every script runs in an empty directory of its own, so screenshots and files of
one do not reach another.
"""
import argparse
import concurrent.futures
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
END = "runner: end of the script"
ASSERTION_FAILED = 4
SECONDS = 120


def frames(lines):
    """Enough frames: the waits, two for each command, and some to spare."""
    commands = [line.split() for line in lines if line.strip() and not line.startswith("#")]
    waits = sum(int(c[1]) for c in commands if c[0] == "wait" and len(c) > 1 and c[1].isdigit())
    return waits + 2 * len(commands) + 50


def run(script, emulator):
    """None when the script passes, else what went wrong."""
    text = script.read_text(encoding="utf-8")
    must_fail = re.search(r"^# runner: must fail", text, re.M)
    if re.search(r"^# runner: Calculation", text, re.M):
        text = "wait 200\nopen_app Calculation\nwait 30\n" + text
    with tempfile.TemporaryDirectory(prefix="numos-script-") as folder:
        for picture in re.findall(r"^screenshot (\S+)", text, re.M):
            (Path(folder) / picture).parent.mkdir(parents=True, exist_ok=True)
        copy = Path(folder) / script.name
        # Without the last line a script that ran out of frames would pass.
        copy.write_text(f'{text.rstrip()}\nlog "{END}"\n', encoding="utf-8")
        command = [emulator, "--headless", "--deterministic", "--quiet", "--fs-sandbox",
                   "--script", copy, "--frames", str(frames(text.splitlines()))]
        try:
            done = subprocess.run(command, cwd=folder, timeout=SECONDS, text=True, errors="replace",
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  env={**os.environ, "SDL_VIDEODRIVER": "dummy", "TMPDIR": folder})
        except subprocess.TimeoutExpired:
            return f"not finished in {SECONDS} s"
    # The first line that says so, else the last one.
    failed = [line for line in done.stdout.splitlines() if "FAIL" in line]
    said = (failed or done.stdout.splitlines()[-1:] or ["no output"])[0].replace(folder + "/", "")
    if must_fail:
        if done.returncode == ASSERTION_FAILED and failed:
            return None
        return f"exit code {done.returncode}, but this control must fail with {ASSERTION_FAILED}"
    if done.returncode:
        return f"exit code {done.returncode}: {said}"
    return None if f"[SCRIPT] {END}" in done.stdout else "the end of the script was not reached"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("emulator", type=Path)
    parser.add_argument("--neo", type=Path, help="emulator built with NeoLanguage")
    parser.add_argument("-j", "--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("names", nargs="*", help="only these scripts, without .numos")
    options = parser.parse_args()

    scripts = sorted(HERE.rglob("*.numos"))
    unknown = set(options.names) - {script.stem for script in scripts}
    if unknown:
        parser.error(f"no such script: {', '.join(sorted(unknown))}")
    if options.names:
        scripts = [script for script in scripts if script.stem in options.names]

    skipped, work = [], {}
    with concurrent.futures.ThreadPoolExecutor(options.jobs) as pool:
        for script in scripts:
            neo = re.search(r"^# runner: neo", script.read_text(encoding="utf-8"), re.M)
            emulator = options.neo if neo else options.emulator
            if emulator:
                work[pool.submit(run, script, emulator.resolve())] = script
            else:
                skipped.append(script.stem)
        problems = {work[job].stem: job.result() for job in concurrent.futures.as_completed(work)}
    problems = {name: problem for name, problem in sorted(problems.items()) if problem}
    for name, problem in problems.items():
        print(f"FAIL {name}: {problem}")
    for name in skipped:
        print(f"skipped {name}: needs --neo")
    print(f"{len(work) - len(problems)} passed, {len(problems)} failed, {len(skipped)} skipped")
    return bool(problems)


if __name__ == "__main__":
    sys.exit(main())
