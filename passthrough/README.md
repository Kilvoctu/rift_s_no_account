# Rift S passthrough for SteamVR

Shows a live camera view of your surroundings inside the SteamVR environment, with no Meta account and no changes to the Oculus runtime.

## Requirements

- Windows 11, Oculus Rift S, Meta Horizon drivers installed
- SteamVR installed and working with the headset
- Camera privacy permission enabled for apps/desktop
- The stock Rift S driver DLL (the launcher checks it and refuses to start if a known-bad patched DLL is installed)

## Install

1. Download `RiftS-Passthrough-vX.Y.Z.zip` from the Releases page.
2. Extract it anywhere.

Source code and build scripts are available in the repository; the zip contains only the runtime files.

## Use

1. Wear the headset; make sure both controllers are awake.
2. Run `Passthrough.cmd`. It starts SteamVR if needed (and waits for it), then the camera frame server, then the overlay.
3. Press the Oculus button to bring up the SteamVR environment.
4. Tap the controllers together to activate passthrough; do it again to deactivate. Each tap must be a real bring-together-then-apart motion.<br>
Just do it lightly, don't break your controllers.

To stop everything, run `Stop-Passthrough.cmd`.

## Files in the zip

```
Passthrough.cmd        start everything
Stop-Passthrough.cmd   stop everything
bin\                   camera frame server, overlay, OpenVR DLL
tools\                 launcher, watchdog, DLL check, elevation helper
README.md              this file
VERSION.txt
SHA256SUMS.txt
```

Logs are written to `%TEMP%\RiftSPassthrough\`.

## Troubleshooting

- **No room view after clapping:** check `%TEMP%\RiftSPassthrough\overlay.log`. If the shm sequence number stops changing, the watchdog restarts the camera
  frame server automatically. You can also restart the whole thing with `Stop-Passthrough.cmd` followed by `Passthrough.cmd`.
- **Overlay fails to start / hangs:** close it and rerun `Passthrough.cmd`;  the overlay must run elevated.
- **Controllers stop tracking:** restore the stock Rift S driver DLL and reconnect the headset to a rear USB 3 port.
- **Never unplug the headset while SteamVR is running.** Close SteamVR first.
