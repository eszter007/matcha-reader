"""Make the bootloader and esptool refuse this image on an ESP32 older than chip revision 3.

The M5Paper builds leave out the compiler workaround for the PSRAM bug of older revisions.
"""
Import("env")

env.Append(ELF2BINFLAGS=["--min-rev-full", "300"])
