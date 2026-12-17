#!/usr/bin/python3

# Adds PlatformIO post-processing to merge all the ESP flash images into a single image.

import os

Import("env", "projenv")

board_config = env.BoardConfig()
firmware_bin = "${BUILD_DIR}/${PROGNAME}.bin"
merged_bin = os.environ.get("MERGED_BIN_PATH", "${BUILD_DIR}/${PROGNAME}-merged.bin")


def merge_bin_action(source, target, env):
    if board_config.get("build.mcu") == "esp32p4":
        # pioarduino 55 runs its own esptool executable and merges the P4
        # bootloader at 0x2000. Keep build.sh's existing output convention.
        from pathlib import Path
        factory = Path(env.subst("${BUILD_DIR}/${PROGNAME}.factory.bin")).read_bytes()
        # The platform logs merge errors without failing the build. Reject
        # a stale factory image left behind by an earlier invocation.
        offset = int(env.subst("$ESP32_APP_OFFSET"), 0)
        if factory[offset:] != Path(env.subst(firmware_bin)).read_bytes():
            raise RuntimeError("P4 factory image does not contain the current app")
        Path(env.subst(merged_bin)).write_bytes(factory)
        return

    flash_images = [
        *env.Flatten(env.get("FLASH_EXTRA_IMAGES", [])),
        "$ESP32_APP_OFFSET",
        source[0].get_abspath(),
    ]
    merge_cmd = " ".join(
        [
            '"$PYTHONEXE"',
            '"$OBJCOPY"',
            "--chip",
            board_config.get("build.mcu", "esp32"),
            "merge_bin",
            "-o",
            merged_bin,
            "--flash_mode",
            board_config.get("build.flash_mode", "dio"),
            "--flash_freq",
            "${__get_board_f_flash(__env__)}",
            "--flash_size",
            board_config.get("upload.flash_size", "4MB"),
            *flash_images,
        ]
    )
    env.Execute(merge_cmd)


env.AddCustomTarget(
    name="mergebin",
    dependencies=firmware_bin,
    actions=merge_bin_action,
    title="Merge binary",
    description="Build combined image",
    always_build=True,
)