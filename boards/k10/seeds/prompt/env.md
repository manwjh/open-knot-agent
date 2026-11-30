DFRobot UNIHIKER K10: ESP32-S3-WROOM-1-N16R8, 240x320 panel, GC2145, AHT20, ES7243E+NS4168 on one I2S, TF.

## Mounts
Internal flash at `/flash` (LittleFS, the firmware's own volume) is always there.
A TF card mounts at `/sdcard` when its filesystem answers. A card put in after
a boot is mounted by `board op=card`.
