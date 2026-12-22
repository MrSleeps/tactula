# Countdown timer

For multiple simultaneous named countdowns, see the optional [Advanced Timers extension](EXTENSIONS.md#advanced-timers). The built-in clock-tile countdown below remains independent.


![timer-running on Tactula ESP32-P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/timer-running-p4.jpg)


Tap a **Clock** tile or hold a **Weather Clock** tile to open the countdown (a short weather-clock tap still shows weather). Choose a seconds or minutes preset or adjust in five-second and one-minute steps up to three hours. Start, pause/resume, add a minute, cancel, or close the card and continue using your dashboard. On expiry the visual alarm appears when the dashboard is available (after any active confirmation or other popup is dismissed); dismiss it to stop the local repeating alarm. One timer per device, held in RAM, so a reboot clears it. It uses monotonic time, not time of day.

Under **Time > Countdown timer alarm**, choose local output on S3 (speaker enabled under Audio), a Home Assistant media player, or both. Local chimes repeat for up to 60 seconds. P4 does not use the S3 audio pins. For a remote sound, place a short audio file in Home Assistant's media directory and enter a URI such as `media-source://media_source/local/timer.mp3` or an HTTP(S) audio URL supported by the player. The remote player receives a `media_player.play_media` request at expiry at its current volume; this can replace existing playback. Enable **Repeat remote alarm until dismissed** to replay after the sound's duration plus a small scheduling margin. If the player was idle before playback and reports an active state afterwards, Tactula additionally waits for it to become idle. If it was already playing music or does not report a usable transition, the measured duration is the fallback. Companion's Tactula alarm URL fills in the measured WAV/MP3 duration automatically; for another URL, leave duration at zero to repeat after a reported playback completion. A manual duration override is only needed if the player does not report playback reliably. A rejected or timed-out request stops repeats. Dismiss stops further requests, but lets the current sound finish; Tactula does not issue a remote stop command that could interrupt unrelated music. Successful service responses are logged in Debug, not shown on the finished card. Playback errors remain visible. Optional timer night mute applies to both outputs. A timer is not a safety-critical reminder.

Paired Companion sounds can be selected in the Time page dropdown. The portal fetches the signed catalogue in bounded pages using the existing paired delivery endpoint; custom URLs remain supported. Companion delivery must be enabled. A stale active player state delays replay by at most ten additional seconds, then the measured duration remains the fallback. Debug logs show the saved repeat option, duration and replay attempts.

The Audio page manages uploaded WAV sounds on S3 and P4. Select a local WAV under Time for S3 speaker playback, or choose an uploaded WAV, Companion sound or media URL for remote playback. Device-hosted WAV playback uses a temporary LAN HTTP URL. WAV duration is read by the audio parser and Companion supplies measured duration for its shared sounds.


