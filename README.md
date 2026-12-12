![Fonias Capture Utility brand banner](assets/readme/banner.png)

# Fonias Capture Utility

Share a webcam or capture-card feed with OBS Studio, Google Meet, and other compatible Windows apps at the same time. Fonias Capture Utility opens each physical input once and publishes it through one or more virtual cameras.

**[Download the Windows x64 installer](https://github.com/heltonfonias/Fonias-Capture-Utility/releases/latest/download/Fonias-Capture-Setup-win-x64.exe)** · [Quick start](#quick-start) · [Build from source](#build-from-source)

![Fonias Capture Utility showing an Elgato HD60 X preview at 3840 × 2160 and 30 fps](assets/readme/4k-preview.png)

*The Overview page showing a 4K30 input from an Elgato HD60 X with a live virtual-camera output.*

## What you can do

| Workspace | What it controls |
| --- | --- |
| **Overview** | Select a virtual camera with its named button, choose a video source, and start sharing. |
| **Video sources** | Select a virtual camera with its named button, then choose the input, resolution, frame rate, and output format. |
| **Virtual cameras** | Add, rename, and remove up to 16 outputs. Several outputs can share one input, and several apps can open the same output. |
| **Settings** | Check for software updates, change the interface language, hide the preview, or manage Windows startup and tray behavior. |

The interface defaults to **English**. **Português (Brasil)**, **Español**, and **简体中文** are available under **Settings → Interface language**.

## Quick start

1. Download and run `Fonias-Capture-Setup-win-x64.exe`. Windows asks for administrator approval to register the virtual cameras.
2. Open **Fonias Capture Utility** from Start. In **Overview**, select an **Output** and a **Video source**, then choose **Start camera**.
3. In OBS, add a **Video Capture Device** and select the virtual camera. In Google Meet, open **Settings → Video → Camera** and select the same name.
4. To add, rename, or remove an output, open **Virtual cameras**. Windows asks for administrator approval the first time you manage cameras in an app session. Refresh the camera picker in other apps to see the latest list.

**Closing the window keeps sharing by default.** Click the tray icon to reopen the window, or right-click it and choose **Exit** to stop sharing and fully close the utility. You can change this behavior in **Settings**. The preview pauses while the window is hidden.

## Fullscreen and audio monitoring

Start your camera in **Overview**. Select **Fullscreen**, double-click the preview, or press **F11**. Move the mouse to reveal the playback controls. Use **Exit fullscreen**, **Esc**, **F11**, or a double-click to return to the window.

**For console gaming**, choose the output in **Video sources** and pick a resolution and frame rate that match the HDMI signal. For example, with an HD60 X, try **1920 × 1080 at 120 fps** for games running at 120 Hz or **2560 × 1440 at 60 fps** for 60 Hz games. Check the live input mode in **Overview**. A 4K30 input provides at most 30 distinct frames per second.

The preview follows incoming frames and uses Direct3D 11 for color conversion and scaling. If the GPU is busy, the preview skips older frames to stay current. Software rendering is available automatically if GPU rendering fails. The capture card, USB connection, and display still contribute to delay. For the lowest gameplay latency, use the card's HDMI passthrough to a display.

Select **Listen** to hear the live camera through your default Windows playback device. If the app cannot match your capture card by name, choose its **Audio input** in Overview. Use the slider or **Mute** in either view. In fullscreen, the mouse wheel and **↑ / ↓** adjust the volume, and **M** toggles mute.

Monitoring follows the selected output and starts muted. The app remembers the audio input, volume, and mute setting for each camera. Choose the audio device separately in OBS or Meet.

## Software updates

The app checks GitHub for updates at startup. You can also select **Settings → Check for updates**. When a new release is available, the prompt shows its changelog and offers **Update and restart**. Live feeds briefly stop during the update and saved camera settings carry over. Windows may ask for approval to update the camera driver. [Changelog](CHANGELOG.md)

## Compatibility and capture tips

- Designed for **Windows 10 or 11 x64**. Physical inputs use Windows Media Foundation. Virtual outputs work with 64-bit DirectShow-compatible apps and browsers. Select audio separately in each app.
- The resolution list comes from the input's Windows driver. A 4K30-capable input can expose **3840 × 2160 at 30 fps**, subject to the capture card, incoming HDMI signal, and USB connection.
- When several outputs share one device, start the feed that needs the highest input quality first. Its mode determines the physical capture, while each virtual output can use its own profile.
- If an input cannot open, release it in the other app, check Windows camera permissions for desktop apps, and try **Refresh inputs**.
- Camera names and profiles persist across upgrades. For manual upgrades or uninstalling, use **Exit** from the tray first. After an upgrade, reopen the apps that use the cameras so they load the current driver.

## Build from source

Use CMake 3.24 or later, Visual Studio with the Desktop development with C++ workload, and a Windows SDK with the FXC shader compiler. Run these commands in a Visual Studio developer shell.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix build/package
ISCC.exe installer\FoniasCapture.iss
```

The last command uses Inno Setup and creates `build\Fonias-Capture-Setup-win-x64.exe`. The smoke test checks simultaneous DirectShow clients with synthetic video, without system-wide camera registration. [Inno Setup downloads](https://jrsoftware.org/inno-setup/downloads)

Record user-facing changes in `CHANGELOG.md` with the code that introduces them. For a release, set `VERSION`, tag the commit as `v<version>`, and copy the matching changelog entry into the GitHub release notes. The in-app updater displays those release notes and verifies the published installer asset's SHA-256 digest.

## Design and credits

The logo, app icon, colors, and UI assets come from the Fonias Capture Utility brand kit. [View the brand board](assets/readme/brand-board.png)

The app includes Microsoft's DirectShow Base Classes under MIT and embeds Inter and a Simplified Chinese UI subset derived from Noto Sans CJK under the SIL Open Font License. The installer includes these notices. [DirectShow license](third_party/directshow/LICENSE) · [Inter license](assets/fonts/LICENSE.txt) · [Noto CJK license](assets/fonts/Noto-CJK-OFL.txt)
