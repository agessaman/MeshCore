"""Stamp both P4 images with the selected SDK's silicon revision limits.

Adapted from MeshSmith/MeshCore meshsmith-v1.18.0-r1,
variants/meshsmith/capture_p4_build.py.
"""
from pathlib import Path
import re
import subprocess

Import("env")


board = env.BoardConfig()
variant = board.get("build.chip_variant", "")
if board.get("build.mcu") != "esp32p4" or variant not in ("esp32p4", "esp32p4_es"):
    raise RuntimeError("EtherMesh revision stamping requires an explicit P4 chip_variant")

platform = env.PioPlatform()
sdk_root = Path(platform.get_package_dir("framework-arduinoespressif32-libs"))
memory = board.get("build.arduino.memory_type", board.get("build.flash_mode", "dio") + "_qspi")
sdk_path = sdk_root / variant / memory / "include" / "sdkconfig.h"
include_paths = {Path(env.subst(str(p))).resolve() for p in env.get("CPPPATH", [])}
if sdk_path.parent.resolve() not in include_paths:
    raise RuntimeError("Selected P4 SDK configuration is absent from compiler include paths")
defines = dict(re.findall(r"^#define\s+(\w+)\s+(\d+)\s*$", sdk_path.read_text(), re.MULTILINE))
cpu_frequency_hz = int(env.subst("$BOARD_F_CPU").strip().rstrip("uUlL"), 0)
sdk_cpu_frequency_hz = int(defines["CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ"]) * 1000000
if cpu_frequency_hz != sdk_cpu_frequency_hz:
    raise RuntimeError(
        f"{env['PIOENV']}: CPU frequency {cpu_frequency_hz} Hz does not match "
        f"selected {variant} SDK requirement {sdk_cpu_frequency_hz} Hz")
minimum = int(defines["CONFIG_ESP32P4_REV_MIN_FULL"])
maximum = int(defines["CONFIG_ESP32P4_REV_MAX_FULL"])
is_es = defines.get("CONFIG_ESP32P4_SELECTS_REV_LESS_V3") == "1"
if is_es != (variant == "esp32p4_es") or not (
        (is_es and 1 <= minimum <= maximum <= 199)
        or (not is_es and 301 <= minimum <= maximum <= 399)):
    raise RuntimeError("Selected P4 SDK has incompatible silicon revision settings")

build_dir = Path(env.subst("$BUILD_DIR"))
boot_elf = sdk_root / variant / "bin" / env.subst(
    "bootloader_${__get_board_boot_mode(__env__)}_${__get_board_f_boot(__env__)}.elf")


def constrain_image(source, target, env):
    source_path = Path(source[0].get_abspath())
    output_path = Path(target[0].get_abspath())
    if output_path.name == "bootloader.bin" and source_path.resolve() != boot_elf.resolve():
        raise RuntimeError("Bootloader ELF does not belong to selected P4 SDK")
    # These are the pinned platform's original elf2image arguments, with only the
    # two revision bounds added. App and bootloader use the same flash encoding.
    esptool = [env.subst("$OBJCOPY").strip('"'), "--chip", "esp32p4"]
    flash = ["--flash-mode", env.subst("${__get_board_flash_mode(__env__)}"),
             "--flash-freq", env.subst("${__get_board_f_image(__env__)}"),
             "--flash-size", board.get("upload.flash_size", "4MB")]
    command = [*esptool, "elf2image", *flash,
               "--min-rev-full", str(minimum), "--max-rev-full", str(maximum)]
    if output_path.name != "bootloader.bin":
        # Arduino adds this to the application builder after creating it.
        command += ["--elf-sha256-offset", "0xb0"]
    command += ["-o", str(output_path), str(source_path)]
    subprocess.run(command, check=True)
    if output_path.name == "bootloader.bin":
        return

    # pioarduino has already merged the unbounded application. Recreate its
    # factory image before the fork's mergebin target checks and copies it.
    factory = build_dir / env.subst("${PROGNAME}.factory.bin")
    merge = [*esptool, "merge-bin", "-o", str(factory), *flash]
    for offset, path in env["FLASH_EXTRA_IMAGES"]:
        merge.extend([str(offset), env.subst(str(path))])
    merge.extend([env.subst("$ESP32_APP_OFFSET"), str(output_path)])
    subprocess.run(merge, check=True)


for filename in ("bootloader.bin", "${PROGNAME}.bin"):
    node = env.subst("$BUILD_DIR/" + filename)
    env.AddPostAction(node, constrain_image)
    # Changing either the SDK or this script must regenerate even cached images.
    env.Depends(node, str(sdk_path))
    env.Depends(node, env.subst("$PROJECT_DIR/variants/ethermesh_1w/stamp_p4_images.py"))
