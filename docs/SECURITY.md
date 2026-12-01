# Security

Tactula has separate controls for access to the web portal, protected widgets and firmware installation. Set them up for the way your screen is used; a PIN on a widget is not a replacement for securing Home Assistant itself.

## Web portal

Enable web authentication to prevent unauthorised changes to settings or PINs. Keep the device on a trusted local network and do not expose its portal directly to the Internet.

## Dashboard PIN

![pin on Tactula ESP32-P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/pin-p4.jpg)



Open Security and set a 4–8 digit numeric dashboard PIN (previously called the widget PIN; existing credentials are retained). In Pages & tiles, enable Require PIN on each supported widget you want to protect.

Under Dashboard security, configure on-screen editing and quick settings independently: allow, require PIN, or disable. The editor also offers Automatic, preserving the previous behaviour of requiring a PIN if configured. Editing any dashboard containing protected widgets always requires authentication, even when editing is otherwise allowed.

PIN-protected quick settings has a configurable inactivity grace period (two minutes by default, or ask every time). It expires on sleep, dashboard locking, reboot, or changes to security settings or the PIN. It does not unlock protected widgets or the editor.

Automatic locking is optional and disabled by default. Choose a timeout between 30 seconds and 30 minutes. After inactivity, or after restarting with automatic locking enabled, the dashboard requires the same PIN to regain local control. A small lock indicator leaves the live dashboard visible; tapping opens the keypad. The display continues updating and Home Assistant and MQTT remain available. The web portal can disable the lock if necessary. Explicit PIN requirements and automatic locking must be disabled before removing the dashboard PIN.

After successful authentication the selected widget unlocks for 30 seconds. Changing pages, entering sleep or restarting locks it again. Unlocking does not automatically perform the original action. If the PIN is removed, protected widgets remain locked until another PIN is configured.

## Firmware PIN

Set a separate 4–8 digit firmware update PIN under Security. Under Maintenance, check Require firmware PIN for touchscreen installation. This is enabled by default when a firmware PIN is configured and applies to physical confirmations, including those requested from the web portal.

Explicitly enabled Home Assistant firmware installation and manual web firmware uploads are unaffected by this requirement. Restrict MQTT publishing access and protect the web portal if you use those routes. Background downloads never install themselves.

PINs are stored as salted PBKDF2 hashes and are not returned by the web portal or included in configuration backups. Five failed attempts trigger a 30-second lockout; PIN entry dialogs expire after two minutes; the inactivity lock remains until unlocked or disabled in the web portal.

## Companion

Companion pairing uses a separate credential. Compare the entire pairing code on the actual touchscreen with the code in Home Assistant before accepting. Normal wallpaper delivery is authenticated but not encrypted. See [Companion](COMPANION.md) for network and pairing details.
