# Security

Tactula has separate controls for access to the web portal, protected widgets and firmware installation. Set them up for the way your screen is used; a PIN on a widget is not a replacement for securing Home Assistant itself.

## Web portal

Enable web authentication to prevent unauthorised changes to settings or PINs. Keep the device on a trusted local network and do not expose its portal directly to the Internet.

## Widget PIN

Open Security and set a 4–8 digit numeric widget PIN. In Pages & tiles, enable Require PIN on each supported widget you want to protect. The on-device dashboard editor also uses the widget PIN.

After successful authentication the selected widget unlocks for 30 seconds. Changing pages, entering sleep or restarting locks it again. Unlocking does not automatically perform the original action. If the PIN is removed, protected widgets remain locked until another PIN is configured.

## Firmware PIN

Set a separate 4–8 digit firmware update PIN under Security. Under Maintenance, check Require firmware PIN for touchscreen installation. This is enabled by default when a firmware PIN is configured and applies to physical confirmations, including those requested from the web portal.

Explicitly enabled Home Assistant firmware installation and manual web firmware uploads are unaffected by this requirement. Restrict MQTT publishing access and protect the web portal if you use those routes. Background downloads never install themselves.

PINs are stored as salted PBKDF2 hashes and are not returned by the web portal or included in configuration backups. Five failed attempts trigger a 30-second lockout; input dialogs expire after two minutes.

## Companion

Companion pairing uses a separate credential. Compare the entire pairing code on the actual touchscreen with the code in Home Assistant before accepting. Normal wallpaper delivery is authenticated but not encrypted. See [Companion](COMPANION.md) for network and pairing details.
