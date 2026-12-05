# PlatformIO extra script: embed the esp-dl YOLO model in the app image.
#
# espressif/coco_detect packs its model and turns it into an assembly file
# with CMake custom commands. PlatformIO's ESP-IDF builder compiles the
# resulting .S but never runs those commands, so this script does the same
# two steps (pack_espdl_models.py, then data_file_embed_asm_aligned.cmake)
# when SCons needs the .S. Which model is packed follows the
# CONFIG_FLASH_COCO_DETECT_* lines of the generated sdkconfig. It also adds
# esp-dl's prebuilt loader library to the link (see below).
Import("env")

import os
import subprocess

PROJECT = env.subst("$PROJECT_DIR")
BUILD = env.subst("$BUILD_DIR")
MANAGED = os.path.join(PROJECT, "managed_components")
ESPDL_LOADER = os.path.join(MANAGED, "espressif__esp-dl", "fbs_loader")
MODELS_DIR = os.path.join(MANAGED, "espressif__coco_detect", "models", "s3")
PACKED = os.path.join(BUILD, "espdl_models", "coco_detect.espdl")
ASM = os.path.join(BUILD, "coco_detect.espdl.S")

MODEL_FILES = {
    "CONFIG_FLASH_COCO_DETECT_YOLO11N_S8_V1": "coco_detect_yolo11n_s8_v1.espdl",
    "CONFIG_FLASH_COCO_DETECT_YOLO11N_320_S8_V1": "coco_detect_yolo11n_320_s8_v1.espdl",
}


def selected_models():
    sdkconfig = os.path.join(PROJECT, "sdkconfig." + env.subst("$PIOENV"))
    with open(sdkconfig, encoding="utf-8") as f:
        enabled = {line.split("=", 1)[0] for line in f if line.strip().endswith("=y")}
    return [os.path.join(MODELS_DIR, name) for key, name in MODEL_FILES.items() if key in enabled]


def build_model_asm(target, source, env):
    models = selected_models()
    if not models:
        print("pio_espdl_model: no CONFIG_FLASH_COCO_DETECT_* model selected")
        return 1
    os.makedirs(os.path.dirname(PACKED), exist_ok=True)
    subprocess.check_call([env.subst("$PYTHONEXE"), os.path.join(ESPDL_LOADER, "pack_espdl_models.py"),
                           "--model_path", *models, "--out_file", PACKED])
    cmake = os.path.join(env.PioPlatform().get_package_dir("tool-cmake"), "bin", "cmake")
    subprocess.check_call([cmake, "-D", "DATA_FILE=" + PACKED, "-D", "SOURCE_FILE=" + ASM,
                           "-D", "FILE_TYPE=BINARY",
                           "-P", os.path.join(ESPDL_LOADER, "cmake", "data_file_embed_asm_aligned.cmake")],
                          cwd=BUILD)
    return 0


# esp-dl links its flatbuffer model loader as a prebuilt library
# (add_prebuilt_library), which PlatformIO does not carry into the final
# link: add it explicitly.
env.Append(LIBS=[env.File(os.path.join(ESPDL_LOADER, "lib", "esp32s3", "libfbs_model.a"))])

# Rebuilt when sdkconfig.defaults changes (model choice); `pio run -t clean`
# also forces it.
env.Command(ASM, os.path.join(PROJECT, "sdkconfig.defaults"),
            env.Action(build_model_asm, "Packing YOLO model into $TARGET"))
