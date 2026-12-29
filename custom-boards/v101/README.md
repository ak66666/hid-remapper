# HID Remapper custom board v101

This variant of HID Remapper combines Bluetooth input devices (up to 8) with up to three USB inputs.

![Custom HID Remapper board v10](../../images/v101/IMG_20261222_104631553.jpg)
![Custom HID Remapper board v10](../../images/v101/IMG_20261222_104700260.jpg)
![Custom HID Remapper board v10](../../images/v101/IMG_20261222_104754752.jpg)
![Custom HID Remapper board v10](../../images/v101/IMG_20261222_104805681_MP.jpg)
![Custom HID Remapper board v10](../../images/v101/IMG_20261222_204134837_HDR.jpg)
![Custom HID Remapper board v10](../../images/v101/IMG_20261222_204316739.jpg)
![Custom HID Remapper board v10](../../images/v101/IMG_20261222_204337120.jpg)
![Custom HID Remapper board v10](../../images/v101/IMG_20261223_200505560_HDR.jpg)
![Custom HID Remapper board v10](../../images/v101/IMG_20261223_201413178.jpg)
![Custom HID Remapper board v10](../../images/v101/IMG_20261223_201427247_HDR.jpg)

# Configuration

This device works with the original configuration page: https://www.remapper.org/config/

For password protection option: https://ak66666.github.io/hid-remapper/
When password is set, the original configuration page will be able to see the configuration, but won't modify it.



# Hardware

Device is built with SEEEED STUDIO XIAO BLE (nRF52840) and RP2040-Zero.

RP2040-Zero is a bridge between XIAO BLE and USB ports.
XIAO BLE runs HID Remapper, controls Bluetooth devices.

The most current manufacturing files are in "...\custom-boards\v101\manufacturing\As Ordered 20261213"
That set is only for the PCB and case printing.
BOM and is provided, the, will require massaging for specific factory format.

Note: I would recommend to use the coming v102 instead of this model.
I.e. use it if you already have RP2040-Zero that you want to utilize.
RP2040-Zero got components on its back (which I completely missed while choosing the board and designed for that device sight unseen).
Its soldering is a bit tricky and may be not looking nice as other SMD-oriented boards, not too hard, just weird.
In v102 RP2040-Zero is replaced with XIAO RP2040 which lays flat on the PCB, overall board layout is the same, and the very same case is used.

