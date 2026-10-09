#!/bin/sh
# Development install of the ARM64 NativeBridge on a rooted (userdebug)
# Android 11 x86_64 emulator image whose native bridge is configured as
# libndk_translation.so (sdk_gphone_x86_64). Nothing in the system image
# changes; a reboot restores the original.
#
#   tools/device/avd_install.sh [build_dir]     (default ~/build/berberis-android)
#
# Our libraries go to /data/local/tmp/berberis/lib64, are copied to a tmpfs
# (/mnt/berberis) that is overlaid on /system/lib64 in init's mount namespace,
# which zygote copies when it starts (ART's linker namespace only
# permits /system/lib64), with libndk_translation.so -> libberberis_arm64.so
# so that ro.dalvik.vm.native.bridge picks ours. SELinux goes permissive
# (the files keep /data labels). Then the framework restarts.
set -eu

build=${1:-$HOME/build/berberis-android}
dir=/data/local/tmp/berberis/lib64

adb root >/dev/null
adb wait-for-device
adb shell setenforce 0
adb shell "rm -rf $dir && mkdir -p $dir"
adb push "$build/src/arm64/libberberis_arm64.so" "$build/libberberis_exec_region.so" \
  "$build"/src/arm64/libberberis_proxy_*.so "$dir/" >/dev/null
adb shell "ln -s libberberis_arm64.so $dir/libndk_translation.so && chmod 644 $dir/*.so"

# overlayfs doesn't take /data as a layer: the files go to a tmpfs first.
cat > /tmp/berberis_mount.sh <<MOUNT
while grep -q " /system/lib64 overlay" /proc/self/mounts; do umount -l /system/lib64; done
while grep -q " /mnt/berberis tmpfs" /proc/self/mounts; do umount -l /mnt/berberis; done
mkdir -p /mnt/berberis
mount -t tmpfs -o mode=755 tmpfs /mnt/berberis
cp -P $dir/* /mnt/berberis/
mount -t overlay overlay -o ro,lowerdir=/mnt/berberis:/system/lib64 /system/lib64
ls -la /system/lib64/libndk_translation.so
MOUNT
adb push /tmp/berberis_mount.sh /data/local/tmp/berberis/mount.sh >/dev/null
rm /tmp/berberis_mount.sh
# In init's mount namespace (adb's): each zygote start unshares a copy of it.
adb shell "sh /data/local/tmp/berberis/mount.sh"
adb shell "stop && start"
echo "installed; framework restarting (logcat -s berberis:* NativeBridge:*)"
