.. SPDX-License-Identifier: GPL-2.0+

Radxa Dragon Q6A
================

The Q6A uses the Qualcomm QCS6490 SoC. The Radxa configuration fragment
builds U-Boot for the ``kodiak_radxa`` TF-A platform on
boards with the LE2 SPI NOR layout.

Build U-Boot
------------

Apply the fragment to the Snapdragon configuration in a clean build
directory::

    export CROSS_COMPILE=aarch64-linux-gnu-
    make O=out qcom_defconfig qcom_qcs6490_radxa_tfa.config
    make O=out -j$(nproc) u-boot.bin

Pass ``out/u-boot.bin`` to TF-A as ``BL33``. U-Boot is linked at
``0x9f800000`` and includes the Dragon Q6A control device tree. The
``UEFI`` partition holds the wrapped TF-A FIP with BL31, OP-TEE and U-Boot.
The raw U-Boot binary alone cannot boot from that partition.

Serial console
--------------

Connect UART5 at 115200 8N1. U-Boot stops at the prompt with autoboot
disabled. The ``tzflash`` block device accesses the boot NOR through the
Storage SiP service. U-Boot reads the QUP firmware from the GPT and loads
the I2C serial engines in FIFO mode.

List the flash partitions and I2C buses, then read the seven time and
date registers of the onboard M41T11::

    => part list tzflash 0
    => i2c bus
    => i2c dev 10
    => i2c md 68 0 7

Onboard HDMI
------------

Connect and power on the monitor before starting the board. The default
build mirrors the serial console on HDMI through the onboard RA620 bridge.
Two DisplayPort lanes carry RGB video at up to 60 Hz.
U-Boot tries the highest common link rate first, then lower rates if
training fails. It selects the largest progressive mode that fits the
trained link and the display processor's clock budget. The single
display pipe on SC7280 accepts up to 2400 pixels per line. Detailed
EDID timings can use reduced blanking.

The other lane pair is wired to USB-A. No USB-C negotiation is required.
Without a monitor, use the serial console.

Radxa Display 10FHD
-------------------

To use the AD003 panel instead of HDMI, apply the display fragment after the
TF-A fragment. The build uses ``fdtoverlay`` to merge the bundled 10FHD
overlay into the U-Boot control device tree::

    make O=out-dsi qcom_defconfig qcom_qcs6490_radxa_tfa.config \
        qcom_qcs6490_radxa_10fhd.config
    make O=out-dsi -j$(nproc) u-boot.bin

Use ``out-dsi/u-boot.bin`` as BL33. The panel runs at 1200 x 1920 with
four DSI lanes in RGB888 burst mode. The serial console remains active.
