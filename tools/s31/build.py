#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the ESP32-S31 calculator firmware without PlatformIO.

PlatformIO has no ESP32-S31 platform with this Arduino core yet, so this script
repeats the compile and link recipe of arduino-esp32 4.0.0 (platform.txt) and
runs it through Ninja.

    tools/s31/build.py fetch     # once: download the pinned toolchain
    tools/s31/build.py           # build, results in out/s31/
    tools/s31/build.py upload    # write the built firmware over USB
    tools/s31/build.py compiledb # compile_commands.json for an IDE

Host: Linux x86-64 with python3 and git.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_TOOLCHAIN = Path(os.environ.get(
    "CALC_S31_TOOLCHAIN", Path.home() / ".cache" / "calc-s31-toolchain"))

# directory, URL, SHA-256. The first four digests are the ones published in
# Espressif's Arduino package index for core 4.0.0.
PACKAGES = (
    ("core",
     "https://github.com/espressif/arduino-esp32/releases/download/4.0.0/"
     "esp32-core-4.0.0.zip",
     "94529fbcec06457dc84f04ce7e5b374e8a82b51b2bdb23ca9a2a719874350d25"),
    ("s31",
     "https://github.com/espressif/arduino-esp32/releases/download/4.0.0/"
     "esp32s31-libs-4.0.0.zip",
     "4316b1ee0481c1860ef8e81ee79113f1ad58720d2be1d60f82a2732408efa5af"),
    ("rv",
     "https://github.com/espressif/crosstool-NG/releases/download/"
     "esp-15.2.0_20251204/"
     "riscv32-esp-elf-15.2.0_20251204-x86_64-linux-gnu.tar.gz",
     "6add89c8c4337857d4e714e3987411bfb1ab13701eaef0492c3beec77673a07e"),
    ("esptool",
     "https://github.com/espressif/esptool/releases/download/v5.3.1/"
     "esptool-v5.3.1-linux-amd64.tar.gz",
     "e9cc641f8e4a0b644b52836d7a6b59f3c6d3261213c5ccc41f8f3c3035d06aa4"),
    ("lvgl",
     "https://codeload.github.com/lvgl/lvgl/tar.gz/refs/tags/v9.5.0",
     "34a955cdf3a2d005507b704e87357af669a114523b6d3f77b5344fdc68717bc6"),
    ("ninja",
     "https://github.com/ninja-build/ninja/releases/download/v1.13.2/"
     "ninja-linux.zip",
     "5749cbc4e668273514150a80e387a957f933c6ed3f5f11e03fb30955e2bbead6"),
)

FLASH_SIZE = "16MB"
APP_OFFSET = 0x10000
PARTITIONS = Path(__file__).with_name("partitions.csv")
BOOTLOADER_OFFSET = 0x2000

CORE_LIBRARIES = ("FS", "LittleFS", "Preferences", "SPI", "Wire")

GIAC_EXCLUDED = ("kdisplay", "k_", "fx", "ti", "Xcas", "Fl_", "Graph", "hist")

CORE_DEFINES = (
    "-DF_CPU=320000000L",
    "-DARDUINO=10607",
    "-DARDUINO_ESP32S31_DEV",
    "-DARDUINO_ARCH_ESP32",
    '-DARDUINO_BOARD=\\"ESP32S31_DEV\\"',
    '-DARDUINO_VARIANT=\\"esp32s31\\"',
    "-DESP32=ESP32",
    "-DCORE_DEBUG_LEVEL=1",
    "-DARDUINO_RUNNING_CORE=1",
    "-DARDUINO_EVENT_RUNNING_CORE=1",
    "-DBOARD_HAS_PSRAM",
    # USB Serial/JTAG peripheral: console and firmware update over one cable.
    "-DARDUINO_USB_MODE=1",
    "-DARDUINO_USB_CDC_ON_BOOT=1",
    "-DARDUINO_USB_MSC_ON_BOOT=0",
    "-DARDUINO_USB_DFU_ON_BOOT=0",
)

# Same feature set as the stock production environment in platformio.ini.
PROJECT_DEFINES = (
    "-DNUMOS_BOARD_CALC_S31=1",
    "-DARDUINO_LOOP_STACK_SIZE=65536",
    "-DNUMOS_SERIAL_BACKEND_USB_CDC=1",
    "-DDOUBLEVAL",
    "-DHAVE_CONFIG_H",
    "-DLV_CONF_INCLUDE_SIMPLE",
    "-DLV_USE_DRAW_SW_ASM=0",
    "-DLV_USE_NATIVE_HELIUM_ASM=0",
    "-DLV_DRAW_SW_ASM_NONE=0",
    "-DLV_DRAW_SW_ASM_NEON=1",
    "-DLV_DRAW_SW_ASM_HELIUM=2",
    "-DLV_DEF_REFR_PERIOD=16",
    "-DNUMOS_USE_GIAC=1",
    "-DGIAC_KHICAS",
    "-DNO_GUI",
    "-DGIAC_GENERIC",
    "-DEMBEDDED",
    "-UCASIO",
    "-DUMAP",
)

LINK_WRAPS = (
    "esp_panic_handler",
    "esp_bt_mem_release",
    "esp_bt_controller_mem_release",
    "_Z21esp_matter_mem_callocjj",
    "_Z22esp_matter_mem_reallocPvj",
    "_Z19esp_matter_mem_freePv",
)


def fetch(toolchain: Path) -> None:
    toolchain.mkdir(parents=True, exist_ok=True)
    for name, url, digest in PACKAGES:
        target = toolchain / name
        if target.exists():
            print(f"{name}: present")
            continue
        archive = toolchain / f"{name}.download"
        print(f"{name}: {url}")
        with urllib.request.urlopen(url) as reply, archive.open("wb") as out:
            shutil.copyfileobj(reply, out, 1 << 20)
        with archive.open("rb") as handle:
            actual = hashlib.file_digest(handle, "sha256").hexdigest()
        if actual != digest:
            raise SystemExit(f"{name}: SHA-256 mismatch: {actual}")
        partial = toolchain / f"{name}.partial"
        shutil.rmtree(partial, ignore_errors=True)
        partial.mkdir()
        if zipfile.is_zipfile(archive):
            with zipfile.ZipFile(archive) as bundle:
                bundle.extractall(partial)
            if name == "ninja":  # zipfile drops the executable bit
                (partial / "ninja").chmod(0o755)
        else:
            with tarfile.open(archive) as bundle:
                bundle.extractall(partial, filter="data")
        partial.rename(target)
        archive.unlink()


def only_child(directory: Path) -> Path:
    children = ([entry for entry in directory.iterdir() if entry.is_dir()]
                if directory.is_dir() else [])
    if len(children) != 1:
        raise SystemExit(f"{directory}: run `build.py fetch` first")
    return children[0]


def sources(directory: Path, suffixes: tuple[str, ...],
            recursive: bool = True) -> list[Path]:
    walk = directory.rglob("*") if recursive else directory.glob("*")
    return sorted(p for p in walk if p.suffix in suffixes and p.is_file())


def esptool_path(toolchain: Path) -> Path:
    return next((toolchain / "esptool").rglob("esptool"))


def upload(toolchain: Path, build: Path, port: str | None) -> int:
    # Separate images, not firmware-full.bin: its padding would erase the
    # saved settings between the partition table and the application.
    command = [esptool_path(toolchain), "--chip", "esp32s31"]
    if port:
        command += ["--port", port]
    command += ["write-flash",
                hex(BOOTLOADER_OFFSET), build / "bootloader.bin",
                "0x8000", build / "partitions.bin",
                hex(APP_OFFSET), build / "firmware.bin"]
    return subprocess.run(command, check=False).returncode


def write_compile_commands(ninja: Path, build: Path, output: Path) -> None:
    """List the project's own files, with the SDK's @flag files expanded."""
    listing = subprocess.run(
        [ninja, "-C", build, "-t", "compdb", "c", "cxx"],
        check=True, capture_output=True, text=True).stdout
    flag_files: dict[str, list[str]] = {}

    def expand(argument: str) -> list[str]:
        if not argument.startswith("@"):
            return [argument]
        if argument not in flag_files:
            flag_files[argument] = shlex.split(Path(argument[1:]).read_text())
        return flag_files[argument]

    entries = []
    for entry in json.loads(listing):
        if not Path(entry["file"]).is_relative_to(ROOT):
            continue
        arguments = [part for argument in shlex.split(entry["command"])
                     for part in expand(argument)]
        entries.append({"directory": entry["directory"],
                        "file": entry["file"],
                        "output": entry["output"],
                        "command": shlex.join(arguments)})
    output.write_text(json.dumps(entries, indent=1) + "\n")
    print(f"{output}: {len(entries)} files")


def write_build_info(build: Path) -> None:
    def git(*args: str) -> str:
        result = subprocess.run(["git", *args], cwd=ROOT, text=True,
                                capture_output=True, check=False)
        return result.stdout.strip() if result.returncode == 0 else ""

    commit = git("rev-parse", "HEAD") or "unknown"
    short = commit[:7]
    dirty = bool(git("status", "--porcelain"))
    text = "\n".join((
        "#pragma once",
        f'#define NUMOS_BUILD_COMMIT "{commit}"',
        f'#define NUMOS_BUILD_COMMIT_SHORT "{short}"',
        f"#define NUMOS_BUILD_DIRTY {int(dirty)}",
        f'#define NUMOS_BUILD_ID "{short}{"-dirty" if dirty else ""}"',
        '#define NUMOS_BUILD_ENVIRONMENT "calc-s31"',
        "",
    ))
    header = build / "generated" / "numos_build_info.h"
    header.parent.mkdir(parents=True, exist_ok=True)
    if not header.exists() or header.read_text() != text:
        header.write_text(text)


def write_ninja(toolchain: Path, build: Path) -> None:
    core = only_child(toolchain / "core")
    sdk = only_child(toolchain / "s31")
    lvgl = only_child(toolchain / "lvgl")
    prefix = only_child(toolchain / "rv") / "bin" / "riscv32-esp-elf-"
    esptool = esptool_path(toolchain)

    sdk_flags = (
        f"@{sdk}/flags/defines -I{ROOT}/src -iprefix {sdk}/include/ "
        f"@{sdk}/flags/includes -I{sdk}/qio_opi/include "
        f"-I{core}/cores/esp32 -I{core}/variants/esp32s31 "
        + " ".join(f"-I{core}/libraries/{name}/src" for name in CORE_LIBRARIES))
    project_flags = " ".join((
        *PROJECT_DEFINES,
        f"-I{lvgl}", f"-I{ROOT}/lib/giac", f"-I{ROOT}/lib/giac/src",
        f"-I{ROOT}/lib/libtommath", f"-I{ROOT}/src/lua",
        f"-I{build}/generated"))

    lines = [
        "ninja_required_version = 1.8",
        f"cc = {prefix}gcc",
        f"cxx = {prefix}g++",
        f"base = {' '.join(CORE_DEFINES)} {sdk_flags}",
        f"project = {project_flags}",
        "rule c",
        f"  command = $cc -MMD -MF $out.d -c @{sdk}/flags/c_flags -Os "
        "$base $flags $in -o $out",
        "  depfile = $out.d",
        "  deps = gcc",
        "  description = CC $in",
        "rule cxx",
        f"  command = $cxx -MMD -MF $out.d -c @{sdk}/flags/cpp_flags "
        "-std=gnu++17 -fexceptions -frtti -Os $base $flags $in -o $out",
        "  depfile = $out.d",
        "  deps = gcc",
        "  description = CXX $in",
        "rule asm",
        f"  command = $cc -MMD -MF $out.d -c -x assembler-with-cpp "
        f"@{sdk}/flags/S_flags -Os $base $flags $in -o $out",
        "  depfile = $out.d",
        "  deps = gcc",
        "  description = AS $in",
        "rule link",
        f"  command = $cxx -Wl,--Map=$out.map -L{sdk}/lib -L{sdk}/ld "
        f"-L{sdk}/qio_opi "
        + " ".join(f"-Wl,--wrap={name}" for name in LINK_WRAPS)
        + f" @{sdk}/flags/ld_flags @{sdk}/flags/ld_scripts "
        f"-Wl,--start-group @$out.rsp @{sdk}/flags/ld_libs -Wl,--end-group "
        "-Wl,-EL -o $out",
        "  rspfile = $out.rsp",
        "  rspfile_content = $in",
        "  description = LINK $out",
        "rule image",
        f"  command = {esptool} --chip esp32s31 elf2image --flash-mode dio "
        f"--flash-freq 80m --flash-size {FLASH_SIZE} $extra -o $out $in",
        "  description = IMAGE $out",
        "rule partitions",
        f"  command = {sys.executable} -I {core}/tools/gen_esp32part.py -q "
        "$in $out",
        "rule merge",
        f"  command = {esptool} --chip esp32s31 merge-bin -o $out "
        "--flash-mode keep --flash-freq keep --flash-size keep "
        f"{BOOTLOADER_OFFSET:#x} $boot 0x8000 $parts {APP_OFFSET:#x} $app",
        "  description = MERGE $out",
    ]

    objects: list[str] = []

    def add(group: str, base: Path, files: list[Path], flags: str) -> None:
        for source in files:
            obj = f"{build}/obj/{group}/{source.relative_to(base)}.o"
            rule = {".c": "c", ".S": "asm"}.get(source.suffix, "cxx")
            lines.append(f"build {obj}: {rule} {source}")
            lines.append(f"  flags = {flags}")
            objects.append(obj)

    every = (".c", ".cpp", ".cc", ".S")
    core_flags = "-DARDUINO_CORE_BUILD -DARDUINO_LOOP_STACK_SIZE=65536"
    add("core", core, sources(core / "cores/esp32", every), core_flags)
    add("core", core, sources(core / "variants/esp32s31", every), core_flags)
    for name in CORE_LIBRARIES:
        add("core", core, sources(core / "libraries" / name / "src", every),
            core_flags)
    add("lvgl", lvgl, sources(lvgl / "src", (".c",)), "$project -O2")
    add("tommath", ROOT, sources(ROOT / "lib/libtommath", (".c",), False),
        "$project -w")
    giac = [p for p in sources(ROOT / "lib/giac/src", (".cc", ".cpp", ".c"),
                               False)
            if not p.name.startswith(GIAC_EXCLUDED) and p.name != "test.cpp"]
    add("giac", ROOT, giac, "$project -DUSE_GMP_REPLACEMENTS -w")
    # CASInt.h uses mbedtls_mpi::s, which Mbed TLS 4 hides without this switch.
    add("app", ROOT, sources(ROOT / "src", (".c", ".cpp", ".cc")),
        "$project -DMBEDTLS_ALLOW_PRIVATE_ACCESS=")

    lines += [
        f"build {build}/firmware.elf: link {' '.join(objects)}",
        f"build {build}/firmware.bin: image {build}/firmware.elf",
        "  extra = --elf-sha256-offset 0xb0",
        f"build {build}/bootloader.bin: image "
        f"{sdk}/bin/bootloader_qio_80m.elf",
        f"build {build}/partitions.bin: partitions "
        f"{PARTITIONS}",
        f"build {build}/firmware-full.bin: merge | {build}/bootloader.bin "
        f"{build}/partitions.bin {build}/firmware.bin",
        f"  boot = {build}/bootloader.bin",
        f"  parts = {build}/partitions.bin",
        f"  app = {build}/firmware.bin",
        f"default {build}/firmware-full.bin",
        "",
    ]
    (build / "build.ninja").write_text("\n".join(lines))


def check_size(firmware: Path) -> int:
    rows = (line.split(",") for line in PARTITIONS.read_text().splitlines()
            if line and not line.startswith("#"))
    slot = next(int(row[4], 16) for row in rows if row[1].strip() == "app")
    size = firmware.stat().st_size
    print(f"firmware {size} bytes, {100 * size / slot:.0f} % of the slot")
    return 0 if size <= slot else 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("command", nargs="?", default="build",
                        choices=("build", "fetch", "compiledb", "upload"))
    parser.add_argument("--toolchain", type=Path, default=DEFAULT_TOOLCHAIN)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "out" / "s31")
    parser.add_argument("--output", type=Path,
                        default=ROOT / "compile_commands.json",
                        help="file that compiledb writes")
    parser.add_argument("--port", help="serial port for upload")
    parser.add_argument("ninja_args", nargs="*",
                        help="passed to ninja (after --)")
    args = parser.parse_args()

    toolchain = args.toolchain.resolve()
    if args.command == "fetch":
        fetch(toolchain)
        return 0
    build = args.build_dir.resolve()
    if args.command == "upload":
        return upload(toolchain, build, args.port)
    build.mkdir(parents=True, exist_ok=True)
    write_build_info(build)
    write_ninja(toolchain, build)
    ninja = Path(shutil.which("ninja") or toolchain / "ninja" / "ninja")
    if args.command == "compiledb":
        write_compile_commands(ninja, build, args.output)
        return 0
    status = subprocess.run([ninja, "-C", str(build), *args.ninja_args],
                            check=False).returncode
    if status != 0:
        return status
    return check_size(build / "firmware.bin")


if __name__ == "__main__":
    sys.exit(main())
