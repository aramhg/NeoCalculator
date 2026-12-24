#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Who may include what around the math API.

1. src/math/api reaches no engine, no tutor, no display and no board header,
   directly or through another header. Only MathApi.cpp reads the tutor's steps,
   to measure them.
2. math/tutor/Derivation.h, which the API names, reaches no display either.
3. Only the files in api_exceptions.txt include an engine from the application
   side. A new one is an error, and so is a line that is no longer needed, so
   the list only gets shorter.
4. The engine behind the API takes degrees or radians from its caller. Only the
   default arguments in its headers name the global setting, for the old apps.
"""
import re
import sys
from pathlib import Path

INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)
FORBIDDEN_DIRS = ("math/giac/", "math/engines/", "math/tutor/", "math/cas/",
                  "apps/", "ui/", "display/", "drivers/", "hal/", "board/")
FORBIDDEN_SYSTEM = re.compile(r"(lvgl|lv_|Arduino|esp_|freertos|giac)")
ENGINES = re.compile(r"math/(giac/|engines/|service/|cas/(?!PSRAMAllocator)|(CalculationEngine|MathEvaluator|Evaluator|"
                     r"EquationSolver|MathAnalysis|GiacBridge)\.h$)"
                     r"|apps/(Matrix|Stats|Regression|Prob)Engine\.h$")
APPLICATIONS = ("apps", "ui", "input", "main.cpp", "SystemApp.cpp", "SystemApp.h")
GLOBAL_ANGLE = re.compile(r"\bg_angleMode\b|\bangleModeIsDeg\b|\blegacyAngleMode\b|AngleModeRuntime\.h")
ANGLE_FROM_CALLER = ("math/giac/GiacEngine.cpp", "math/giac/GiacMathEngine.cpp",
                     "math/CalculationEngine.cpp", "math/Quantity.cpp")
SOURCES = {".h", ".hpp", ".cpp", ".inc"}


def includes(src, file):
    """(name as written, path under src or None) of every include."""
    for name in INCLUDE.findall(file.read_text(encoding="utf-8", errors="replace")):
        found = next((p for p in (file.parent / name, src / name) if p.is_file()), None)
        found = found and found.resolve()
        yield name, found.relative_to(src).as_posix() if found and found.is_relative_to(src) else None


def chain_errors(src, start, allowed=()):
    """Every forbidden header that the files of start reach."""
    queue = [(path, "") for path in start]
    seen, errors = set(), []
    while queue:
        path, chain = queue.pop()
        if path in seen:
            continue
        seen.add(path)
        chain = f"{chain} -> {path}" if chain else path
        for name, found in includes(src, src / path):
            if found is None:
                if FORBIDDEN_SYSTEM.match(name) and name not in allowed:
                    errors.append(f"{chain} -> <{name}>: not allowed here")
            elif found.startswith(FORBIDDEN_DIRS) and not found.startswith(tuple(allowed)):
                errors.append(f"{chain} -> {found}: not allowed here")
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
                         for _, found in includes(src, file) if found and ENGINES.match(found)
                         and Path(found).stem != file.stem}
    return uses


def main():
    here = Path(__file__).resolve().parent
    src = (Path(sys.argv[1]) if len(sys.argv) > 1 else here.parents[1] / "src").resolve()
    lines = (here / "api_exceptions.txt").read_text(encoding="utf-8").splitlines()
    allowed = {tuple(line.split()) for line in lines if line and not line.startswith("#")}
    uses = application_uses(src)
    api = [f.relative_to(src).as_posix() for f in sorted((src / "math/api").iterdir())
           if f.suffix in SOURCES]
    errors = [] if api else ["src/math/api is empty"]
    measures = "math/api/MathApi.cpp"
    errors += chain_errors(src, [file for file in api if file != measures])
    errors += chain_errors(src, [measures], ("math/tutor/", "esp_heap_caps.h"))
    # MathSteps is this type. It stays a container of steps, without a screen.
    errors += chain_errors(src, ["math/tutor/Derivation.h"],
                           ("math/tutor/", "esp_heap_caps.h"))
    errors += [f"{a} includes {b}: use math/api/MathApi.h" for a, b in sorted(uses - allowed)]
    errors += [f"{a} no longer includes {b}: remove it from api_exceptions.txt"
               for a, b in sorted(allowed - uses)]
    errors += [f"{file} reads the global angle mode: take it as an argument"
               for file in [*ANGLE_FROM_CALLER, *(f.relative_to(src).as_posix()
                                                  for f in sorted((src / "math/giac").glob("*.inc")))]
               if GLOBAL_ANGLE.search((src / file).read_text(encoding="utf-8"))]
    print(*errors, sep="\n", end="\n" if errors else "")
    print(f"math API dependencies: {len(errors)} errors, {len(uses)} old engine includes left")
    return bool(errors)


if __name__ == "__main__":
    sys.exit(main())
