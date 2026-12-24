# Rack Live for Mac

**Live mixing. VST3 hosting. Seamless audio routing.**

https://github.com/user-attachments/assets/b92b38de-ea3e-47cb-98d9-d347189e829d

<p align="center">
  <a href="https://github.com/CircuitCat7277/Rack-Live/releases/download/v0.2.2/Rack-Live-0.2.2-arm64.dmg"><img src="docs/media/download-macos.svg" width="398" alt="Download Rack Live for macOS (DMG)"></a><br>
  <sub>Free public beta 0.2.2 · Apple silicon · macOS 14 or later · Not notarized</sub>
</p>

[Install](#install) · [Start mixing](#start-mixing) · [Update](#update)

Rack Live puts your audio interface and the apps playing on your Mac under one set of mixer controls. Turn down a browser while keeping your backing track up, give the singer a separate monitor mix, or recall a soundcheck before a show.

**Freeware · Made with AI · Apple silicon · macOS 14 or later**  
Mac Audio requires macOS 14.2 or later.

## Install

**Rack Live 0.2.2 is a public beta.** The app is ad-hoc signed, the optional driver installer is unsigned and the DMG is not notarized. macOS may block installation. Review [Apple’s security guidance](https://support.apple.com/en-us/102445) and keep Gatekeeper enabled.

1. [Download Rack Live 0.2.2 for Apple silicon](https://github.com/CircuitCat7277/Rack-Live/releases/download/v0.2.2/Rack-Live-0.2.2-arm64.dmg). Open the DMG.
2. Quit Rack Live if it’s running. Drag **Rack Live** to **Applications**. Choose **Replace** if updating the same edition.
3. **For audio interfaces or automatic app capture**, eject the DMG. You don’t need a driver.
4. **For manual loopback only**, open **Rack Live Audio Loop.pkg** inside the DMG. This optional package installs a system-wide audio driver and requires administrator approval. After installation, eject the DMG and restart your Mac.
5. Lower your monitors and open **Rack Live** from Applications. Allow the audio permissions needed for your sources.

[Release notes and optional SHA-256 verification](https://github.com/CircuitCat7277/Rack-Live/releases/tag/v0.2.2)

## Start mixing

Turn down your monitors first. Use headphones when monitoring an open microphone. Choose a bank in the menu beside **Rack Live** and click **Enable**. The gear opens Settings. **Apply** starts monitoring.

| What you want to hear | How to set it up |
| --- | --- |
| Microphone, guitar or line inputs | Choose **Live Rack**, select the audio interface and output, set sample rate and buffer, then apply. Assign a hardware input to each strip. |
| A fader for each playing app | Choose **Mac Audio**, set Input to **Auto App Audio**, select your output and apply. Start playback in each app. Use **Excluded apps** to restore sources you removed. |
| All Mac playback on one strip | In the **Mac Audio** bank choose **Mac Audio** as the input and apply. |

Switch banks to change the view. **Disable** disconnects a bank and keeps its mix. Lower the output before re-enabling a saved route.

### Arrange the mixer

Drag a strip left or right by its background, meter or name. Its plug-ins, levels and sends move with it. Inputs and AUX returns stay in their own groups, and the master stays fixed. Drag an insert vertically to change the effect order.

### Resume Mac Audio

After your Mac wakes, Rack Live refreshes capture once the output is available. Auto App Audio also reconnects when playback resumes after five minutes of inactivity. If stereo playback sounds one-sided, check the output device and reselect the app on its strip.

### Host VST3 plug-ins

Install compatible signed VST3 effects from a trusted source. Disable the banks, open **Settings → Scan for plug-ins**, then re-enable your bank. Use the arrow on an insert slot to search for an effect. Open **Rack** to adjust the chain. The video shows example controls.

### Build a monitor or effects mix

Open **Send/Return** and raise a channel’s send to an AUX. For headphones, choose a separate physical output on the return and use a pre-fader send for independent levels. For shared ambience, put a reverb on the return, set it fully wet and adjust each channel’s send.

### Save a soundcheck

Open **Snapshots**, enter a name and save the current bank. Select its name and confirm recall to replace the current mix. Keep the same plug-ins installed to recall their settings.

### Optional loopback for streaming

Use **Rack Live Audio Loop** when you want to route a player’s output manually. The driver appears as **Rack Live Audio** in the promo. The package replaces an existing installation of that driver in place.

1. After installing the optional package and restarting, choose **Rack Live Audio Loop** as the player’s output.
2. In **Mac Audio**, select **Choose app** on the existing player strip and pick **Rack Live Audio Loop**.
3. Keep Rack Live’s output on headphones, speakers or an audio interface to prevent feedback. Switch the player back to its usual output when finished.

Test the route at low volume before a live session. Driver installation and live loopback on the renamed device still need testing.

## Update

Updates are manual. Check **Releases** for the latest version and read its release notes before a show.

1. Save your snapshots, back up your Mac and quit Rack Live.
2. Open the newer DMG, drag Rack Live to Applications and choose **Replace** for the same edition. Keep a differently branded or older development edition separate.
3. Reopen Rack Live, confirm input and output choices, then check a saved mix at low volume.

The app stores mixer files in `~/Library/RackLiveConsoleHost`. Snapshots also use local WebKit storage. Leave both in place when updating. Keep the previous installer until you have tested the new version. If you use the driver, run the optional package in the DMG to update it. Replacing the app alone leaves the driver unchanged.

[Build and licence notes](docs/BUILD.md) · [JUCE](docs/JUCE.md) · [VST3 SDK](docs/VST3.txt)

<p align="right">
  <img src="docs/media/circuit-cat.png" alt="Circuit Cat" width="105">
</p>
