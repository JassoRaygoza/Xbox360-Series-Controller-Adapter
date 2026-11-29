# Xbox Series X|S Controller Adapter for Xbox 360

Use Xbox Series X|S wireless controllers on an Xbox 360 with the Microsoft Xbox Wireless Adapter for Windows. The adapter plugs directly into the console and presents up to four controllers as standard Xbox 360 gamepads.

The driver supports buttons, sticks, triggers, vibration, and the Guide button. It also handles controller reconnection after sleep and includes stereo and virtual surround game audio for wired headsets connected to the controller.

## Requirements

| Item | What you need |
| --- | --- |
| Console | An Xbox 360 running kernel `2.0.17559.0` and configured to load XEX plugins at startup with DashLaunch or an equivalent loader. |
| Controller | An Xbox Series X or Xbox Series S wireless controller. |
| Wireless adapter | The Microsoft Xbox Wireless Adapter for Windows. Both the slim model (`045E:02FE`) and the original model (`045E:02E6`) are supported. |
| Storage | A FAT32 USB drive for the plugin and adapter firmware. |
| Setup computer | A PC with Windows 10 (version 1803 or later) or Windows 11 and internet access to download the firmware. |
| Headset (optional) | A wired headset or headphones connected to the controller's 3.5 mm jack. |

## Installation

1. Download or clone this repository and keep its folder structure. Use the current `xa.xex` from the [packaged build](dist/xadapter/audio-continuity/Apps/xadapter/xa.xex).
2. On Windows, run [get-firmware.cmd](xadapter/get-firmware.cmd) from the `xadapter` folder. It downloads both firmware files from Microsoft, verifies their checksums, and saves them in `xadapter\Apps\xadapter`.
3. Copy `xa.xex` into that same folder. Copy the generated `Apps` folder to the root of the USB drive so it contains these files.

   ```text
   Apps/
     xadapter/
       xa.xex
       xone_dongle_02fe.bin
       xone_dongle_02e6.bin
   ```

4. Open the `launch.ini` used by the console. Under `[Plugins]`, put the following path in a free plugin slot. Use the slot number available in your setup and preserve the other plugin entries. If `xa.xex` already has an entry, keep that entry and back up the old file before replacing it.

   ```ini
   [Plugins]
   plugin5 = Usb:\Apps\xadapter\xa.xex
   ```

5. Connect the USB storage drive and the Microsoft wireless adapter to the Xbox 360. Start the console and wait for the wireless adapter ready notification.
6. Press the pairing button on the wireless adapter. Hold the pairing button on the controller until its Xbox button flashes rapidly. Once the light stays on, check that the controller works on the dashboard.

## Everyday Use

- **Reconnect after sleep.** Turn the controller back on. It should reconnect to the adapter using its existing pairing.
- **Switch back from a PC.** Put the controller in pairing mode. If the adapter is idle, it keeps listening for pairing requests. If another controller is connected, press the pairing button on the adapter to open a pairing window.
- **Use a headset.** Plug it into the controller while the console is running. Game audio starts streaming after the driver negotiates the connection. Unplugging the headset releases the audio capture.

## Headset Audio Profiles

The controller reports the sample rate and channel count it accepts. The driver's highest negotiated format is two-channel PCM at 48 kHz and 16 bits. The controller's analog jack carries the resulting stereo signal, including virtual surround when enabled.

| Profile | Behavior |
| --- | --- |
| `auto` | Default. Sends a clean stereo mix for stereo content and switches to binaural audio when a stereo headset is active and the game uses the center or surround channels. |
| `stereo` | Keeps a conventional stereo mix. An overload limiter preserves the left-right balance during loud passages. |
| `binaural` | Uses measured head-related impulse responses to render the 5.1 mix into two channels. A mono connection receives the standard mix. |

For a permanent choice, save `auto`, `stereo`, or `binaural` as the only line in `Apps/xadapter/audio-mode.txt` on the USB drive and restart the console. Save the file as plain ASCII or UTF-8 without a byte order mark.

With XBDM enabled, run `python xadapter/xbox360/xa.py audio stereo` to change the profile until the next boot. Replace `stereo` with either of the other profile names as needed. `xa.py status` shows the requested and active profiles.

If binaural rendering falls behind and could delay controller input, playback switches to stereo. Reconnect the headset or select an audio profile again to retry binaural playback.

The new profiles passed local mixing and buffer tests. Listening tests on a physical console are still pending.

## Troubleshooting

- **The adapter never becomes ready.** Check that `launch.ini` points to `xa.xex` and that the two firmware files are in the same folder. Confirm that you have one of the supported Microsoft adapters.
- **The controller keeps flashing.** With the adapter ready, press its pairing button again and put the controller back into pairing mode.
- **The adapter stops responding.** The plugin attempts USB recovery when possible. If it remains unavailable, reconnect the Microsoft wireless adapter and leave the USB storage drive connected.
- **The headset has no audio.** Confirm that it is connected to the controller's 3.5 mm jack. If XBDM is already enabled on the console, use the status command below to check whether the plugin sees the headset, captures audio, and completes USB transfers.

### Optional Diagnostics

In PowerShell, run the following commands from the repository root. Replace `192.0.2.10` with your console's local IP address. Use `watch` in place of `status` to follow changes live.

```powershell
$env:XBOX = '192.0.2.10'
python xadapter/xbox360/xa.py status
```

## Source and Credits

- `xadapter/` contains the native adapter driver and headset support. The [development guide](xadapter/docs/DEVELOPMENT.md) covers building and testing it. The driver is based on [Jacckii's Xbox360-Series-Controllers-Native](https://github.com/Jacckii/Xbox360-Series-Controllers-Native) and uses the [GPL license](xadapter/LICENSE).
- `wireless-input360/` contains a separate Windows-to-Xbox 360 input bridge. It is based on [UncreativeXenon's WirelessInput360](https://github.com/UncreativeXenon/WirelessInput360) and uses the [MIT license](wireless-input360/LICENSE).
- `dist/` contains the current plugin and archived builds. The [SHA-256 manifest](dist/SHA256SUMS) covers the packaged files.
- The binaural filters use diffuse-field equalized KEMAR measurements by Bill Gardner and Keith Martin, copyright 1994 MIT Media Laboratory. The [original measurements](https://sound.media.mit.edu/resources/KEMAR.html) and [filter generator](xadapter/tools/generate_kemar.py) document the source and conversion.
