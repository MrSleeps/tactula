# Voice Assist

Voice Assist is an optional V3 extension for the Waveshare ESP32-P4 7B. You can use it to talk to Home Assistant through the screen's microphone and hear replies through its speaker or a separate Home Assistant media player. Other boards should not be assumed to support it. For visual feedback from a separate voice satellite (including techo5), use [Assist Display](ASSIST_DISPLAY.md) on compatible P4 hardware; it does not require Voice Assist.

## Set it up

First, make sure a voice assistant works in Home Assistant under **Settings > Voice assistants**. It needs speech-to-text, a conversation agent and text-to-speech. Try a command using Home Assistant itself before setting up Tactula.

1. Install the compatible Voice Assist extension from **Extensions** and start it.
2. Open the **Voice** page in the device portal and select the Assist pipeline you want to use.
3. Test the microphone and speaker. Start with a low speaker volume.
4. Choose Single Command or Continuous conversation and set your preferred wake/listening and end sounds.
5. Save the settings. Enable extension autostart if you want it to be available after reboot.

For hands-free listening, upload a compatible microWakeWord v2 model and enable local wake-word detection. Stop listening before replacing the model or changing its inference parameters. Start with the model's recommended settings.

If it wakes up when nobody is speaking to it, increase the detection threshold gradually. If it struggles to hear its wake word, lower it a little. The default is 50%; 100% effectively disables detection. Make sure the microphone openings aren't blocked by a case or stand.

On the Waveshare, the microphone settings also include gain, boost and source. Gain is adjustable from 0 to 37.5 dB in supported steps, boost from 0 to 24 dB, and the source can be Combined, Mic 1 or Mic 2. Change one setting at a time and test an ordinary spoken command. Too much gain or boost can amplify the TV or distort speech. These controls are also available through MQTT discovery on compatible running Voice Assist builds.

## Room-aware commands

Enable MQTT discovery in Tactula, then assign the resulting device to an area in Home Assistant. With compatible firmware, Voice Assist passes the device's Home Assistant identity to Assist. This lets an area-aware conversation agent understand requests such as "turn on the lights" in the room where the screen is installed. You can still name another room explicitly.

## Using another speaker

With compatible firmware and MQTT discovery enabled, Home Assistant exposes three switches for the running Voice Assist extension:

- **Microphone:** turns capture and wake-word listening on or off. Muting during a conversation cancels it; enabling the microphone restores your saved listening preference. This is a software control, not a physical microphone disconnect.
- **Internal speaker:** chooses whether voice replies play locally or are sent as text over MQTT for Home Assistant to handle.
- **Continuous conversation:** allows follow-up turns. Turning the internal speaker off forces Single Command mode.

To play replies on a Sonos or another Home Assistant media player, switch off Internal speaker and create an automation like the one below. Replace `abcdef` with the six-character MQTT device suffix and replace both example entity IDs with your own TTS engine and media player. The suffix is part of the device's MQTT topic, not its Home Assistant registry ID.

```yaml
alias: Tactula - voice replies on external speaker
triggers:
  - trigger: mqtt
    topic: tactula/abcdef/voice/reply
actions:
  - action: tts.speak
    target:
      entity_id: tts.example
    data:
      media_player_entity_id: media_player.example
      message: "{{ trigger.payload }}"
mode: queued
```

The reply is a plain-text, non-retained MQTT message. Wake and end sounds remain local and can be configured separately. If MQTT is disconnected, external replies aren't played locally as a fallback. You can automate the Internal speaker switch in Home Assistant to use different speakers at different times of day. Use the discovered Volume control on devices with local audio enabled to adjust their speaker volume; it does not change the volume of an external media player. The top bar can indicate when the microphone or internal speaker is disabled.

## Send an announcement from Home Assistant

On firmware with MQTT announcements support, use `mqtt.publish` to send text to the screen. This does not open the microphone, play a wake sound or start a conversation.

```yaml
action: mqtt.publish
data:
  topic: tactula/abcdef/voice/speak
  payload: >-
    {{ {'text': 'The washing machine has finished.',
        'sent_at': now().timestamp() | int} | to_json }}
  retain: false
```

Replace the device suffix as above. The module uses the selected Assist pipeline's TTS voice when the internal speaker is enabled, or sends the text to the external reply topic when it is disabled. It accepts 1–1024 UTF-8 bytes of text, rejects stale requests and can hold one pending announcement for up to 60 seconds while busy. Don't retain announcement messages or send a reply back to the speak topic.

## If something isn't working

- No Voice menu: check that the extension is installed, compatible and running.
- No response: test the Assist pipeline in Home Assistant, check the microphone switch and try adjusting the wake-word threshold.
- No external audio: check the Internal speaker switch, MQTT connection, the exact reply topic and your TTS automation.
- Room commands don't work: check the MQTT device is registered and assigned to the intended area, and that your conversation agent supports area-aware commands.
- Settings disappear after stopping the extension: start it again. The Voice menu is supplied by the extension, so it isn't available while stopped.

[Back to the V3 guide](V3_GUIDE.md)
