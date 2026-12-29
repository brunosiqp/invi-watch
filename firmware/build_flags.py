# PlatformIO script: the version comes from one place, firmware/VERSION, and the core's own headers
# that the board library needs are made visible to it (same as LilyGoLib's scripts/platformio_build.py).
Import("env")

from os.path import join

with open(join(env.subst("$PROJECT_DIR"), "VERSION"), encoding="ascii") as f:
    version = f.read().strip()
env.Append(CPPDEFINES=[("FIRMWARE_VERSION", env.StringifyMacro(version))])

core = env.PioPlatform().get_package_dir("framework-arduinoespressif32")
env.Append(CPPPATH=[join(core, "libraries", name, "src") for name in ("SPI", "Wire")])