# A USB upload must start NEXUS even if a user app was started last:
# flash an empty otadata (instead of boot_app0.bin) so the factory partition boots.
import os
Import("env")

blank = os.path.join(env.subst("$PROJECT_DIR"), "otadata_blank.bin")


def swap(path):
    return blank if str(path).endswith("boot_app0.bin") else path


env.Replace(FLASH_EXTRA_IMAGES=[(off, swap(path)) for off, path in env.get("FLASH_EXTRA_IMAGES", [])])
env.Replace(UPLOADERFLAGS=[swap(flag) for flag in env.get("UPLOADERFLAGS", [])])
