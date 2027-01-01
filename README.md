# Gleem for OBS

An OBS Studio plugin that brings your Gleem overlays and your IRL Sidekick into OBS: sign in to Gleem once, then pick them from a list. No URL to copy from the dashboard.

## Features

- **Gleem scenes.** Turns an overlay into a real OBS scene, with your camera or game in its slots.
  - Things you design behind a slot stay behind it, and things in front stay in front.
  - Rounded corners, borders and fit come from the Overlay Editor. You need no other plugin for them.
  - Text, shapes, images and short videos run in OBS itself. Only live content, such as widgets, needs a browser.
  - What you publish on gleem.gg updates the scene, also while you are live. Your own sources in it stay as they are.
  - Without a connection to gleem.gg, OBS starts with the last version it had, minus the live content.
- **Gleem Overlay source.** Shows a scene from the Overlay Editor, landscape or vertical, drawn by OBS's own Browser Source. What you publish on gleem.gg shows up by itself.
- **Gleem IRL Sidekick source.** It behaves like a Media Source, and decoding is done by OBS's own Media Source. Audio filters, monitoring, the mixer and sync offset work as usual.
- **Gleem dock.** Shows your IRL Sidekick's stream on its way to your scene: each link as thick as its bitrate, the last two minutes, and the scene it ends up in. Fits under the preview as well as in a side column.
- **Controls.** Start, stop or restart an IRL Sidekick's stream and change its bitrate from the dock, if you turn that on.
- **Scene switching.** Shows an offline scene when your IRL Sidekick's stream drops and your online scene once it is back. Off until you set it up.
- **Sign in with Gleem.** Uses the OAuth device flow: the plugin opens `gleem.gg/activate`, you approve, and that is all. Tokens refresh on their own.
- **Waits for your stream.** The source only connects while ingest has your stream. When you go live again it picks the stream back up within a few seconds, with nothing to click.
- **Your stream and overlay URLs stay private.**
  - They hold a secret, so the plugin keeps them in memory only. They are never written to the scene collection.
  - The secret is replaced with `[redacted]` in the OBS log file.
  - If you ask for a new URL on gleem.gg, the source fetches it by itself; for an overlay that takes up to a minute.
- **Rented Gleem OBS machines** sign in automatically through the token the machine provides.

## Installation

Download the build for your platform from the [releases](https://github.com/gleem-gg/obs-gleem/releases):

| Platform | File |
| --- | --- |
| Windows | `obs-gleem-*-windows-x64.exe` (installer) or `.zip` |
| macOS | `obs-gleem-*-macos-universal.pkg` |
| Ubuntu / Debian | `obs-gleem-*-x86_64-linux-gnu.deb` |
| Flatpak OBS | build it with `./flatpak/build.sh` (see below) |

It needs OBS Studio 31 or later. Restart OBS after installing.

On Windows, the installer puts the plugin in `C:\ProgramData\obs-studio\plugins\obs-gleem`. To use the `.zip` instead, extract it to `C:\ProgramData\obs-studio\plugins`; for a portable OBS, extract it to the `plugins` folder of that installation (OBS 33 or later).

## Usage

### Gleem scenes

1. Publish an overlay in the Overlay Editor on gleem.gg.
2. In OBS, right-click in the scene list and choose **Add Gleem Scene…**. Pick the overlay and its layout, and click **Add scene**.
3. For each slot, choose one of your sources, or click **Create…** to make a new one.

A slot only shows a source: the camera keeps its own filters and its own entry in the mixer, and can be in several slots, each with its own corners.

If several visible slots in a scene show the same source, its sound is mixed in once.

Gleem's items are locked. To leave one out, hide it: a deleted one comes back. If you move one anyway, the next time you publish puts it back; turn off **Move items when I publish changes on gleem.gg** to keep your positions. If you delete a slot in the editor, its item goes from OBS too; a source that only this slot showed is gone after the next restart. If you change what a slot is for, such as from camera to game, it asks for a new source. An HDR camera is shown in SDR in a slot.

### Set up OBS from gleem.gg

Open **Tools → Gleem Settings** and click **Turn on** under **Set up OBS from gleem.gg**. The plugin asks for one more permission (`obs:control`), so approve it once on gleem.gg. While OBS runs, you can then add an overlay to OBS in the Overlay Editor and choose what each slot shows: a source you have, or a new camera, game or screen.

- The plugin asks gleem.gg for what to do; nothing connects to your computer. It knows four commands: add an overlay as a scene, list devices, choose a slot's source, and make one. Nothing else in OBS can be changed this way.
- The names of your scenes, sources, windows and devices are only sent while you have the editor open for this OBS. The dock says when it is: the scenes icon turns green, and under the preview it says so next to it.
- While you stream or record, the editor asks before it changes what a slot shows.
- Tick **Show pictures in the editor** to see there what your sources show. It is off until you do.
  - You see live video of the sources in the scene's slots, or of the finished Gleem scene. It goes straight from OBS to your browser where the network allows, and otherwise through a relay of gleem.gg. It has no sound.
  - OBS draws the sources into one 1080p picture at up to 30 frames per second and encodes it apart from your stream, on the graphics card if it can. It takes up to 8 Mbit/s, or 4 when it starts while you stream.
  - Without such a connection, small pictures go to gleem.gg about once a second instead, every two seconds while you stream or record, and are not kept.
  - All of it only while you look in the editor. A camera whose scene is not shown turns on for that. While the video runs, OBS does not let you change its video settings.
- On Linux, most systems ask for the screen or window on the computer itself.

### Overlays as one source

1. Publish an overlay in the Overlay Editor on gleem.gg.
2. In a scene, add a source with **+** and choose **Gleem Overlay**.
3. Sign in if you have not yet, then pick the overlay and its layout.

If you signed in with version 0.1, click **Allow access to your overlays** and approve once more. The source needs an OBS with the Browser Source, which some Linux packages leave out.

### IRL Sidekick

1. In a scene, add a source with **+** and choose **Gleem IRL Sidekick**.
2. Click **Sign in with Gleem**. Your browser opens gleem.gg; check that it shows the same code, then approve.
3. Pick your IRL Sidekick from the list and click **OK**.

The source's properties show its current status, such as "Waiting for the IRL Sidekick to go live". You can also open **Tools → Gleem Settings** to see who is signed in or to sign out. Signing out revokes the sign-in on gleem.gg.

| Setting | What it does |
| --- | --- |
| IRL Sidekick | The device to show. Offline ones are marked. |
| Use hardware decoding when available | Passed on to OBS's media decoder. |
| Disconnect when not visible | Only pull the stream while the source is shown in program or preview. Off by default, so switching to the scene is instant. |

### Dock and scene switching

Open the dock with **Docks → Gleem**. Each link of the IRL Sidekick flows in from the left, as thick as its bitrate. Together they fill a river that shows the last two minutes, or the time since the stream started, now on the left, and leads to the scene it is shown in. A dropout in that time is a thin thread. A link that is down is crossed out, and one that loses more than 5 % is orange. The two minutes fill up while the dock is open. Problems show as a few words with a warning sign; hover or click them for the whole story.

To switch scenes automatically, click **Choose scenes** in it, or later the sliders next to **Scene switching** (in a side column: the account icon, then **Scene switching settings…**), choose an online and an offline scene, and tick **Switch scenes automatically**.

| Setting | What it does |
| --- | --- |
| IRL Sidekick | Whose stream decides. By default the one that streams; once it has, it stays that one until you change this setting or restart OBS. |
| Online scene, Offline scene | The scenes to switch between. |
| Highest RTT | A round trip above this counts as unhealthy. 0 accepts any. |
| Switch to offline after | How long the stream has to be unhealthy first. The online scene comes back with the first healthy answer. |
| Start paused when OBS starts | Wait for **Resume** each time. |

- The stream is unhealthy when gleem.gg says so: the IRL Sidekick is offline or not streaming, has no encoder or no working link, or its stream does not arrive at Gleem.
- If gleem.gg cannot be reached, refuses the sign-in, or does not say how the stream is doing, the scene stays as it is.
- The IRL Sidekick reports every 5 seconds and ingest every 10, so a drop takes 5 to 20 seconds to show up, plus the time you set.
- The two scenes in the dock are buttons that switch by hand. Automatic switching goes on and switches again with the next change, so pause it first to stay on a scene.
- **Settings → Hotkeys** in OBS has hotkeys to pause, resume, toggle, and switch to either scene.

#### Controlling an IRL Sidekick

Click **Turn on controls** in the dock. The plugin then asks for one more permission (`irl:write`), so approve it once more on gleem.gg. Without this, everything else keeps working and the plugin can only read.

- **Start**, **Stop** and **Restart** act on the stream, not on the device. Stop and Restart ask first.
- The button with two numbers is the bitrate window, the lowest and the highest bitrate in Mbit/s. An IRL Sidekick that is offline gets it once it is back.
- The dock says whether it worked, failed, or the IRL Sidekick was offline. gleem.gg only confirms that it passed a command on, so the plugin watches what the IRL Sidekick reports next, which takes some seconds.

Rented Gleem OBS machines have no controls, as their token can only read.

#### Coming from IRL Control

The first time it starts, the plugin takes over the scenes, RTT limit, threshold, IRL Sidekick and hotkeys from [obs-irl-control](https://github.com/gleem-gg/obs-irl-control), if that was set to **Gleem IRL**. Its token is not taken over: sign in instead. Switching stays off until you turn it on, and paused for as long as IRL Control is loaded, so remove that plugin and restart OBS. IRL Control remains the plugin for Belabox and srtrelay. Its text sources are not part of this plugin.

#### obs-websocket

Stream Deck, chat bots and other tools can use `CallVendorRequest` with the vendor name `gleem`. The requests have the same names as IRL Control's:

| Request | What it does |
| --- | --- |
| `GetStatus` | Returns `configured`, `enabled`, `running`, `paused`, `blocked_by`, `device`, `state` (`online`, `offline` or `unknown`), `marked_offline`, `ms_rtt`, `mbps`, `links`, `offline_duration`, `missing_scene` and `last_error`. |
| `GetConfig` | Returns the settings. |
| `Pause`, `Resume`, `TogglePause` | Control automatic switching. |
| `ForceOnline`, `ForceOffline` | Switch by hand. |

All but `GetConfig` answer with the status. The vendor events are `StreamOffline` (with `offline_duration`), `StreamReconnected` and `PausedChanged` (with `paused`).

### Rented Gleem OBS machines

When OBS gets a token in `GLEEM_API_TOKEN` (and optionally `GLEEM_API_URL`), the plugin uses it and hides sign-in. That token needs the `irl:read` scope, and `overlays:read` for overlays, which rentals do not grant yet.

## Development

The build is based on the [OBS plugin template](https://github.com/obsproject/obs-plugintemplate). It uses libobs, obs-frontend-api, Qt 6 and libcurl.

### Linux, against the Flatpak OBS

This uses the OBS Flatpak's own SDK and installs into the sandbox's per-user plugin directory:

```bash
flatpak install flathub org.freedesktop.Sdk//26.08   # must match `flatpak info com.obsproject.Studio`
flatpak run --devel --filesystem=$PWD --command=bash com.obsproject.Studio -c '
  cmake -S . -B build-flatpak -G Ninja -DCMAKE_PREFIX_PATH=/app -DCMAKE_BUILD_TYPE=RelWithDebInfo -DLINUX_PORTABLE=ON &&
  cmake --build build-flatpak &&
  cmake --install build-flatpak --component portable'
```

This needs OBS 33 or later and installs to `~/.var/app/com.obsproject.Studio/data/obs-studio/plugins/obs-gleem/`. Delete any older copy in `~/.var/app/com.obsproject.Studio/config/obs-studio/plugins/obs-gleem/`, which OBS marks as legacy. Alternatively, `./flatpak/build.sh` builds and installs a proper Flatpak extension; it needs `flatpak-builder`.

### Windows, macOS, Ubuntu

Use the template's presets, e.g. `cmake --preset windows-x64` or `cmake --preset macos`, then build. CI does the same in `.github/workflows/build-project.yaml`.

## Releasing

1. Set the version in `buildspec.json`, then tag `vX.Y.Z` and push the tag. CI builds every platform and creates a draft release. The draft has no Windows files yet: the build CI keeps as an artifact is unsigned.
2. On the Windows machine with the Certum card plugged in, run `.\packaging\windows\release.ps1 vX.Y.Z` and enter the card's PIN when asked. It signs the DLL, the installer and its uninstaller, verifies the DLL's and the installer's signatures, and attaches the installer and zip to the draft. It needs [gh](https://cli.github.com), `signtool` from the Windows SDK, [Inno Setup](https://jrsoftware.org/isinfo.php) and proCertumCardManager with the card's certificate registered. `-DryRun` signs without uploading.
3. Check the draft and publish it.

CI runs on these triggers:
- `v*` tags build every platform and create a draft release;
- pull requests build when opened;
- the **Dispatch** workflow builds on demand.

### Against a local gleem.gg

| Variable | Purpose |
| --- | --- |
| `GLEEM_API_URL` | Base URL, e.g. `http://127.0.0.1:8000`. Tokens are kept per base URL. |
| `GLEEM_OAUTH_CLIENT_ID` | The `gla_…` id of a public app with the device flow enabled on that instance. The default is the production "Gleem for OBS" app, set at build time with `-DGLEEM_OAUTH_CLIENT_ID=`. |

To run a second OBS with its own settings next to your usual one, set the variable inside the sandbox; `flatpak run --env=` does not override it:

```bash
flatpak run --command=sh com.obsproject.Studio -c 'export XDG_CONFIG_HOME=/tmp/obs-test; exec obs --multi'
```

### How it works

| File | Role |
| --- | --- |
| `src/sidekick-source.cpp` | The source. It wraps a private `ffmpeg_source`, renders its video, and passes its audio on through `obs_source_output_audio`, so filters apply. A worker thread connects only while gleem.gg reports the device as `ingest.publishing`, and stops the child's reconnect attempts otherwise. |
| `src/overlay-source.cpp` | The overlay source. It wraps a private `browser_source` and checks the overlay's address every minute. |
| `src/source-common.cpp` | What both sources share: passing on a wrapped source's audio, and the account part of the properties. |
| `src/gleem-account.cpp` | Sign-in, token refresh (the refresh token rotates on each use, so refreshes are serialised), and one shared poll of `GET /api/v1/irl/devices` every 5 seconds while a source, the open dock or scene switching needs it. |
| `src/irl-device.cpp` | Reads the answer of `GET /api/v1/irl/devices`, telling "does not stream" from "did not say". |
| `src/scene-switcher.cpp` | Scene switching: decides with each answer, every 2 seconds while it is on. Also its settings, hotkeys and obs-websocket requests. |
| `src/sidekick-controls.cpp` | Sends `POST /api/v1/irl/devices/{uuid}/commands` and `PUT …/bitrate` (scope `irl:write`) and reads the outcome from the device list. |
| `src/gleem-dock.cpp`, `src/switching-dialog.cpp` | The dock and the scene switching settings. |
| `src/river-view.cpp`, `src/dock-buttons.cpp` | What the dock draws itself: the stream's way to the scene, and its buttons. |
| `src/remote-setup.cpp`, `src/capture-devices.cpp` | Setting up OBS from gleem.gg: polls `POST /api/v1/obs/sync` every 10 seconds, every second while the editor is open, and runs the commands in its answer. Devices come from the lists in OBS's own source properties. |
| `src/live-video.cpp`, `src/mosaic-source.cpp` | The live video for the editor: a private source draws all sources into one picture, a view of its own feeds it to an encoder, and [libdatachannel](https://github.com/paullouisageneau/libdatachannel) (MPL-2.0, built in) sends it as WebRTC. The handshake goes through the commands. |
| `src/source-pictures.cpp` | The small pictures for the editor: draws a source small, copies it from the graphics card a moment later so OBS does not wait, and makes a JPEG. |
| `src/scene-menu.cpp`, `src/settings-dialog.cpp` | **Add Gleem Scene…** in OBS's scene list, and the settings window. |
| `src/log-redact.cpp` | Wraps OBS's log handler and redacts play tickets and overlay addresses. FFmpeg's own messages that bypass OBS's log, written straight to stderr, are not covered. |

The pull URL comes from `GET /api/v1/irl/devices/{uuid}/playback` (scope `irl:read`), an overlay's from `GET /api/v1/overlays/{id}` (scope `overlays:read`).

## License

GPL-2.0-or-later. See [LICENSE](LICENSE).
