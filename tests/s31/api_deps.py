#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Who may include what around the math API.

1. src/math/api reaches no engine, no tutor, no display and no board header,
   directly or through another header.
2. Only the files in api_exceptions.txt include an engine from the application
   side. A new one is an error, and so is a line that is no longer needed, so
   the list only gets shorter.
"""
import re
import sys
from pathlib import Path

INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)
FORBIDDEN_DIRS = ("math/giac/", "math/engines/", "math/tutor/", "math/cas/",
                  "apps/", "ui/", "display/", "drivers/", "hal/", "board/")
FORBIDDEN_SYSTEM = re.compile(r"(lvgl|lv_|Arduino|esp_|freertos|giac)")
ENGINES = re.compile(r"math/(giac/|engines/|cas/(?!PSRAMAllocator)|(CalculationEngine|MathEvaluator|Evaluator|"
                     r"EquationSolver|MathAnalysis|GiacBridge)\.h$)")
APPLICATIONS = ("apps", "ui", "input", "main.cpp", "SystemApp.cpp", "SystemApp.h")
SOURCES = {".h", ".hpp", ".cpp", ".inc"}


def includes(src, file):
    """(name as written, path under src or None) of every include."""
    for name in INCLUDE.findall(file.read_text(encoding="utf-8", errors="replace")):
        found = next((p for p in (file.parent / name, src / name) if p.is_file()), None)
        found = found and found.resolve()
        yield name, found.relative_to(src).as_posix() if found and found.is_relative_to(src) else None


def api_errors(src):
    queue = [(f.relative_to(src).as_posix(), "") for f in sorted((src / "math/api").iterdir())
             if f.suffix in SOURCES]
    if not queue:
        return ["src/math/api is empty"]
    seen, errors = set(), []
    while queue:
        path, chain = queue.pop()
        if path in seen:
            continue
        seen.add(path)
        chain = f"{chain} -> {path}" if chain else path
        for name, found in includes(src, src / path):
            if found is None:
                if FORBIDDEN_SYSTEM.match(name):
                    errors.append(f"{chain} -> <{name}>: not allowed in the math API")
            elif found.startswith(FORBIDDEN_DIRS):
                errors.append(f"{chain} -> {found}: not allowed in the math API")
            else:
                queue.append((found, chain))
    return errors


def application_uses(src):
    uses = set()
    for root in APPLICATIONS:
        path = src / root
        for file in [path] if path.is_file() else path.rglob("*"):
            if file.suffix in SOURCES:
                uses |= {(file.relative_to(src).as_posix(), found)
                         for _, found in includes(src, file) if found and ENGINES.match(found)}
    return uses


def main():
    here = Path(__file__).resolve().parent
    src = (Path(sys.argv[1]) if len(sys.argv) > 1 else here.parents[1] / "src").resolve()
    lines = (here / "api_exceptions.txt").read_text(encoding="utf-8").splitlines()
    allowed = {tuple(line.split()) for line in lines if line and not line.startswith("#")}
    uses = application_uses(src)
    errors = api_errors(src)
    errors += [f"{a} includes {b}: use math/api/MathApi.h" for a, b in sorted(uses - allowed)]
    errors += [f"{a} no longer includes {b}: remove it from api_exceptions.txt"
               for a, b in sorted(allowed - uses)]
    print(*errors, sep="\n", end="\n" if errors else "")
    print(f"math API dependencies: {len(errors)} errors, {len(uses)} old engine includes left")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
