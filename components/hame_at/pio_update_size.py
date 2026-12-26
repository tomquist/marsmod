# PlatformIO post-script (registered by hame_at's __init__.py), not an ESPHome
# module.
#
# An update is stored compressed in the download partition before it replaces
# the firmware. An image that does not fit there can be flashed by wire, but a
# module with it can never be updated over the air again. Say so now, not when
# it is inside a battery.

from pathlib import Path

Import("env")  # noqa: F821 (SCons)

DOWNLOAD_PARTITION = 0xA6000


def _check(source, target, env):
    for image in Path(env.subst("$BUILD_DIR")).glob("image_*_app.ota.rbl"):
        size = image.stat().st_size
        print(f"Update: {size} of {DOWNLOAD_PARTITION} bytes")
        if size > DOWNLOAD_PARTITION:
            print(f"error: the update is {size - DOWNLOAD_PARTITION} bytes too large for the download partition, so "
                  "this image could not be updated over the air. Leave something out: captive_portal, api encryption, "
                  "extras or families of hame_auto.")
            return 1
    return None


env.AddPostAction("$BUILD_DIR/raw_firmware.elf", _check)  # noqa: F821
