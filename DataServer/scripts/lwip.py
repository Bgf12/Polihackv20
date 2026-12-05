"""
PlatformIO extra script: build LwIP from the STM32CubeH7 framework package.

The stm32cube builder in PlatformIO only compiles the HAL, CMSIS, BSP
components and the ST USB middleware; third-party middlewares (LwIP) are left
to the project. We compile the subset we need:

    core/*.c, core/ipv4/*.c, netif/ethernet.c, apps/mdns/mdns.c

Port headers (arch/cc.h, ...) come from LwIP/system (ST's bare-metal port);
lwipopts.h lives in the project's include/ directory.
"""
import os

Import("env")  # noqa: F821  (provided by SCons)

platform = env.PioPlatform()  # noqa: F821
fw_dir = platform.get_package_dir("framework-stm32cubeh7")
lwip_dir = os.path.join(fw_dir, "Middlewares", "Third_Party", "LwIP")

if not os.path.isdir(lwip_dir):
    raise SystemExit("LwIP not found in framework-stm32cubeh7: %s" % lwip_dir)

env.Append(  # noqa: F821
    CPPPATH=[
        os.path.join(lwip_dir, "src", "include"),
        os.path.join(lwip_dir, "system"),
    ]
)

env.BuildSources(  # noqa: F821
    os.path.join("$BUILD_DIR", "LwIP"),
    os.path.join(lwip_dir, "src"),
    src_filter=[
        "-<*>",
        "+<core/*.c>",
        "+<core/ipv4/*.c>",
        "+<netif/ethernet.c>",
        "+<apps/mdns/mdns.c>",
    ],
)
