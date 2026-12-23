# Troubleshooting

This document shows common issues and possible solutions while using the device features.

- [Troubleshooting](#troubleshooting)
    - [Cannot See the Device on the Network](#cannot-see-the-device-on-the-network)
    - [Connection Drops or Times Out](#connection-drops-or-times-out)
    - [Upload Fails](#upload-fails)
    - [Saved Password Not Working](#saved-password-not-working)
    - [BMP Manga Cover Is Too Dark](#bmp-manga-cover-is-too-dark)

### Cannot See the Device on the Network

**Problem:** Browser shows "Cannot connect" or "Site can't be reached"

**Solutions:**

1. Verify both devices are on the correct network
   - Check your computer/phone Wi-Fi settings
   - In **Join Network** mode, your computer/phone and CrossPoint Reader must be on the same Wi-Fi network
   - In **Create Hotspot** mode, your computer/phone must be connected to the `Matcha-Reader` hotspot
2. Double-check the IP address
   - Make sure you typed it correctly
   - Include `http://` at the beginning
   - Try the displayed IP address if `http://matcha.local/` does not resolve
3. Try disabling VPN if you're using one
4. Some networks have "client isolation" enabled - use Create Hotspot mode or check with your network administrator
5. Updated from an older version? Older versions used `http://crosspoint.local/` and a hotspot named `CrossPoint-Reader`. Now they are `http://matcha.local/` and `Matcha-Reader`: update your bookmarks and scripts, and you can forget the old network on your phone or computer. Upload options saved on the Files page start from their defaults once.

### Connection Drops or Times Out

**Problem:** Wi-Fi connection is unstable

**Solutions:**

1. Move closer to the Wi-Fi router, or use Create Hotspot mode for a direct connection
2. Check signal strength on the device (should be at least `||` or better)
3. Avoid interference from other devices
4. Try a different Wi-Fi network if available

### Upload Fails

**Problem:** File upload doesn't complete or shows an error

**Solutions:**

1. Check that the SD card has enough free space
2. Check that the filename is valid for the SD card filesystem
3. Try uploading a smaller file first to test
4. Refresh the browser page and try again
5. If WebSocket upload fails repeatedly, refresh the page and retry with the HTTP fallback path

### Saved Password Not Working

**Problem:** Device fails to connect with saved credentials

**Solutions:**

1. When connection fails, you'll be prompted to "Forget Network"
2. Select **Forget Network?** to remove the saved password
3. Reconnect and enter the password again
4. Choose to save the new password

### BMP Manga Cover Is Too Dark

Older firmware could generate an almost-black Library thumbnail when the first manga page was
already a BMP. Thumbnail filenames intentionally remain stable across firmware updates, so an
existing cached image is not replaced automatically.

Delete the affected manga's `thumb_*.bmp` files from its `/.crosspoint/manga_*` cache directory.
The Library will regenerate the missing thumbnails with the corrected BMP downscaler. You do not
need to reconvert the manga, and EPUB/XTC cover caches are unaffected.
