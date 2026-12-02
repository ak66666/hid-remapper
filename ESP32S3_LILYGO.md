



How to Flash the Artifact

1. Download remapper-esp32s3-bin from the completed GitHub Actions run and unzip it.
2. Hold the BOOT button (GPIO 0) while plugging the LILYGO T-Dongle-S3 into USB.
3. Flash the single merged image at offset 0x0 using either:
	• Web browser (no install needed): Open ESP Web Tool in Chrome/Edge, connect to the T-Dongle-S3 serial port, select hid_remapper_esp32s3_merged.bin at offset 0x0, and click Program.
	• Command line (esptool):bash
		esptool.py --chip esp32s3 write_flash 0x0 hid_remapper_esp32s3_merged.bin
