"""PlatformIO builder of [env:calc-s31]: runs tools/s31/build.py.

The espressif32 platform has no ESP32-S31. The pioarduino platform has it, but
its installation removes and replaces the packages of the ESP32-S3
environments. This environment uses the `native` platform instead, which
brings no packages; platformio_pre.py puts this file in place of its builder.
"""

import subprocess

from SCons.Script import (COMMAND_LINE_TARGETS, AlwaysBuild, Default,
                          DefaultEnvironment)

env = DefaultEnvironment()

# Giac needs about 400 MB of memory per compiler process, and PlatformIO
# asks for one process per CPU thread unless it gets -j.
MAX_JOBS = 6

TOOL = [env.subst("$PYTHONEXE"), env.subst("$PROJECT_DIR/tools/s31/build.py"),
        "--build-dir", env.subst("$BUILD_DIR")]


def run(*steps):
    for step in steps:
        status = subprocess.run([*TOOL, *step], check=False).returncode
        if status != 0:
            return status
    return 0


jobs = min(int(env.GetOption("num_jobs")), MAX_JOBS)
build = (["fetch"], ["build", "--", "-j", str(jobs)])

if "compiledb" in COMMAND_LINE_TARGETS:
    env.Exit(run(["fetch"], ["compiledb", "--output",
                             env.subst("$COMPILATIONDB_PATH")]))


def build_firmware(target, source, env):
    return run(*build)


def upload_firmware(target, source, env):
    port = env.subst("$UPLOAD_PORT")
    return run(*build, ["upload", *(["--port", port] if port else [])])


env.Replace(PROGNAME="firmware", PROGSUFFIX=".elf")
firmware = env.Alias(
    "buildprog", None, env.VerboseAction(build_firmware, "Building firmware"))
AlwaysBuild(firmware)
Default(firmware)
AlwaysBuild(env.Alias(
    "upload", None, env.VerboseAction(upload_firmware, "Uploading firmware")))
