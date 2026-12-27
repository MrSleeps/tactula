# Photo frame

On compatible Tactula 3.3 P4 builds, [Assist Display](ASSIST_DISPLAY.md) can overlay the active photo frame during a conversation. Photo rotation resumes when the orb closes; screen-off and night settings still apply.

Photo frame mode turns the idle touchscreen into a photograph display with an optional clock and weather. Touch the screen to return to the dashboard.

## Setup

![photoframe on Tactula ESP32-P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/photoframe-p4.jpg)



Open Screen in the device web portal. Select Photo frame as the idle action and set an inactivity timeout greater than zero. Photo frame entry uses touch inactivity rather than the Home Assistant presence hold used for ordinary screen dimming. Set the photograph rotation interval separately from the normal dashboard wallpaper interval.

The Screen page also contains options for:

- Clock visibility and size.
- Clock background.
- Weather entity (or use the dashboard Weather Clock).
- Temperature selection and weather icon visibility.
- Animated transitions.

Manual activation is available from the touchscreen's top pull-down panel. Night settings and manual screen-off can prevent automatic entry. If the media detail card is set to keep the display awake, close it before testing the inactivity timer.

## Pictures

The photo frame normally uses the wallpaper gallery. With a shared gallery it can begin with the current dashboard wallpaper. Local uploads and downloaded wallpapers can be used without Companion.

With [Tactula Companion](COMPANION.md), assign a Photo frame only gallery to the device to use a separate collection. A gallery marked Both can be used in either mode. Separate gallery usage requires microSD and matching firmware. Leaving photo frame mode returns to the dashboard wallpaper.

## If it does not start

Check the inactivity timeout, night settings and gallery assignment. Allow sync to finish; the wallpaper portal should list pictures as Photo frame or Both. Try the manual photo frame button. In Tactula 2.0 the firmware retries unsuccessful automatic entry and rearms it when gallery membership changes. If the issue persists, include the firmware version, board and relevant diagnostics in a bug report.

## Notifications

In Tactula 2.0, an incoming notification temporarily exits the photo frame. The slideshow stays suspended while notifications are pending and restarts after the final dismissal, without waiting for the inactivity timeout. The restarted frame may show a different photograph. Explicit screen-off and night blackout take precedence. See [Notifications](NOTIFICATIONS.md).
