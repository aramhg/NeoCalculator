"""Keep boot_app0.bin out of the ESP32-S31 upload and factory image.

It selects an OTA slot. This board has one application slot, and at the usual
offset 0xE000 the partition table has NVS, where the settings are.
"""

import os

Import("env")

# (offset, path) pairs become offset, path, offset, path... in the flags.
images = env.get("FLASH_EXTRA_IMAGES", [])
kept = [image for image in images
        if os.path.basename(env.subst(image[1])) != "boot_app0.bin"]
if len(kept) != len(images) - 1:
    raise SystemExit("boot_app0.bin is not where s31_flash_images.py expects it")
env.Replace(FLASH_EXTRA_IMAGES=kept)

flags = list(env.get("UPLOADERFLAGS", []))
for index, flag in enumerate(flags):
    if os.path.basename(env.subst(str(flag))) == "boot_app0.bin":
        env.Replace(UPLOADERFLAGS=flags[:index - 1] + flags[index + 1:])
        break
