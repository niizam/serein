#!/bin/sh
# Undoes tools/device/avd_install.sh without a reboot: removes the overlay on
# /system/lib64 and the tmpfs, restarts the framework. The image's own native
# bridge (libndk_translation.so) is active again; SELinux stays permissive
# until reboot.
set -eu
adb root >/dev/null
adb wait-for-device
adb shell 'while grep -q " /system/lib64 overlay" /proc/self/mounts; do umount -l /system/lib64; done
  while grep -q " /mnt/berberis tmpfs" /proc/self/mounts; do umount -l /mnt/berberis; done'
adb shell "stop && start"
echo "uninstalled; framework restarting"
