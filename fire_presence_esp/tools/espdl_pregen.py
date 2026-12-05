# PlatformIO pre-build script for the ESP-DL pedestrian_detect model.
#
# ESP-DL embeds its model with add_custom_command() steps (pack the .espdl,
# then turn it into an aligned .S). PlatformIO's builder does not run CMake
# custom commands, so this script produces the same two files with ESP-DL's
# own tools before compilation:
#   $BUILD_DIR/espdl_models/pedestrian_detect.espdl
#   $BUILD_DIR/pedestrian_detect.espdl.S   (symbol _binary_pedestrian_detect_espdl_start)
import os
import subprocess

Import("env")  # noqa: F821  (provided by PlatformIO/SCons)

proj = env.subst("$PROJECT_DIR")
build = env.subst("$BUILD_DIR")
espdl = os.path.join(proj, "esp-dl", "esp-dl")
model = os.path.join(proj, "esp-dl", "models", "pedestrian_detect", "models", "s3",
                     "pedestrian_detect_pico_s8_v1.espdl")
packed = os.path.join(build, "espdl_models", "pedestrian_detect.espdl")
asm = os.path.join(build, "pedestrian_detect.espdl.S")


def stale(out, src):
    return not os.path.isfile(out) or os.path.getmtime(out) < os.path.getmtime(src)


if os.path.isfile(model):
    os.makedirs(os.path.dirname(packed), exist_ok=True)
    if stale(packed, model):
        print("espdl_pregen: packing", os.path.basename(model))
        subprocess.check_call([env.subst("$PYTHONEXE"),
                               os.path.join(espdl, "fbs_loader", "pack_espdl_models.py"),
                               "--model_path", model, "--out_file", packed])
    if stale(asm, packed):
        cmake = os.path.join(env.PioPlatform().get_package_dir("tool-cmake"), "bin", "cmake")
        print("espdl_pregen: generating", os.path.basename(asm))
        subprocess.check_call([cmake,
                               "-D", "DATA_FILE=" + packed,
                               "-D", "SOURCE_FILE=" + asm,
                               "-D", "FILE_TYPE=BINARY",
                               "-P", os.path.join(espdl, "fbs_loader", "cmake",
                                                  "data_file_embed_asm_aligned.cmake")],
                              cwd=build)
else:
    print("espdl_pregen: no ESP-DL pedestrian model found, skipping")

# ESP-DL links its prebuilt FlatBuffers model loader with add_prebuilt_library(),
# which PlatformIO also ignores: add it to the final link explicitly.
fbs_lib_dir = os.path.join(espdl, "fbs_loader", "lib", "esp32s3")
if os.path.isfile(os.path.join(fbs_lib_dir, "libfbs_model.a")):
    env.Append(LIBPATH=[fbs_lib_dir], LIBS=["fbs_model"])
