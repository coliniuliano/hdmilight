#!/bin/sh
# idf.py for the oneboard (revision A: splitter, capture chip and ESP32-S31 on one PCB), with the --preview the
# ESP32-S31 target still needs and this project's build directory and sdkconfig.
#   ./idf-oneboard.sh set-target esp32s31     (once)
#   ./idf-oneboard.sh build
#   ./idf-oneboard.sh -p /dev/cu.usbmodemXXXX flash monitor
cd "$(dirname "$0")"
exec idf.py --preview -B build-oneboard -D SDKCONFIG=sdkconfig.oneboard "$@"
