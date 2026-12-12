# Changelog

## 0.9.0

### Faster preview for console gaming

- The preview now reads the newest capture frame directly while the app shares it with virtual cameras. It no longer waits for a round trip through shared memory.
- Fonias requests the next frame from Windows before processing the current one. If the preview falls behind, it skips older frames.
- In fullscreen, press **G** or click **Game mode** to let supported displays show frames sooner. This can cause horizontal tearing. Game mode starts off, remembers your choice, and only affects fullscreen preview.
- The capture resolution, frame rate, and virtual camera settings stay unchanged. The preview improvements work with Game mode on or off.

## 0.8.0

### Smoother fullscreen and windowed previews

- Removed the 30 fps preview limit. Each new capture frame wakes the preview, including at 60 and 120 fps on supported inputs.
- Direct3D 11 now handles color conversion and scaling on the GPU. The preview skips stale frames when it falls behind and switches to software rendering if GPU rendering fails.
- Requested low-latency capture from Windows and kept the capture card's native progressive NV12 format when available.
- Your saved camera modes stay the same. For fast gameplay, choose the highest frame rate your source and capture card support together in **Video sources**.

## 0.7.0

### Fullscreen preview

- Choose **Fullscreen** on Overview, double-click the preview, or press F11. Move the mouse to reveal the controls. Return to the window with **Exit fullscreen**, Escape, F11, or a double-click.
- Fullscreen uses the current monitor and preserves the video aspect ratio. Entering fullscreen also works when the windowed preview is hidden.

### Capture card audio

- Choose **Listen** to hear the selected live camera through the default Windows playback device. Use **Audio input** to pick the capture card manually if Windows lists it under a different name.
- Adjust the volume slider or mute in either view. In fullscreen, use the mouse wheel or Up and Down keys for volume and M to mute or resume.
- Monitoring starts muted. The app saves the chosen audio input, volume and mute setting for each virtual camera.

## 0.6.0

### Camera management

- Select a virtual camera with its named button in **Overview** and **Video sources**. The physical video source remains a dropdown.
- Each output has its own **Remove camera** button in **Virtual cameras**. Remaining outputs retain their Windows camera identities and settings. The final remaining camera stays registered.
- Approve the first camera-management action in a session to add, rename, or remove more cameras without another administrator prompt. The approval ends when you exit the utility.

### Software updates

- Fonias Capture Utility checks GitHub for new releases on startup. You can also check from **Settings → Check for updates**.
- The update prompt shows the release changelog. Choose **Update and restart** to download and verify the installer, update the existing installation, and reopen the utility.

## Earlier versions

See the [GitHub release history](https://github.com/heltonfonias/Fonias-Capture-Utility/releases) for versions before 0.6.0.
