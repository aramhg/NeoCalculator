"""Two corrections that [env:calc-s31] needs to build with PlatformIO."""

import os

Import("env")

# The only .S file of LVGL 9.5.0 is for Arm Helium. It includes C headers even
# when Helium is switched off, and the RISC-V assembler stops on them.
env.AddBuildMiddleware(lambda node: None, "*/lvgl/*helium*.S")

# The dependency finder links FS but does not give its headers to LittleFS.
core = env.PioPlatform().get_package_dir("framework-arduinoespressif32")
env.Append(CPPPATH=[os.path.join(core, "libraries", "FS", "src")])
