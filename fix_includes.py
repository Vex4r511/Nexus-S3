# The framework's USB and WiFi libraries need the FS and Network headers.
# Adding the paths from Python keeps Windows backslashes intact.
import os
Import("env")

fw = env.PioPlatform().get_package_dir("framework-arduinoespressif32")
env.Append(CPPPATH=[os.path.join(fw, "libraries", name, "src") for name in ("FS", "Network")])
