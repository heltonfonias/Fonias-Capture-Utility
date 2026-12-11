![Fonias Capture Utility brand banner](assets/readme/banner.png)

# Fonias Capture Utility

Share a webcam or capture-card feed with OBS Studio, Google Meet, and other compatible Windows apps at the same time. Fonias Capture Utility opens each physical input once and publishes it through one or more virtual cameras.

**[Download the Windows x64 installer](https://github.com/heltonfonias/Fonias-Capture-Utility/releases/latest/download/Fonias-Capture-Setup-win-x64.exe)** · [Quick start](#quick-start) · [Build from source](#build-from-source)

![Fonias Capture Utility showing an Elgato HD60 X preview at 3840 × 2160 and 30 fps](assets/readme/4k-preview.png)

*The Overview page showing a 4K30 input from an Elgato HD60 X with a live virtual-camera output.*

## What you can do

| Workspace | What it controls |
| --- | --- |
| **Overview** | Choose an input and output, start sharing, and check the preview. |
| **Video sources** | Pick a resolution and frame rate reported by the input's Windows driver, then select NV12, YUY2, or RGB24 for the output. |
| **Virtual cameras** | Create and rename up to 16 outputs. Several outputs can share one input, and several apps can open the same output. |
| **Settings** | Change the interface language, hide the preview, start with Windows, or control close-to-tray behavior. |

The interface defaults to **English**. **Português (Brasil)**, **Español**, and **简体中文** are available under **Settings → Interface language**.

## Quick start

1. Download and run `Fonias-Capture-Setup-win-x64.exe`. Windows asks for administrator approval to register the virtual cameras.
2. Open **Fonias Capture Utility** from Start. In **Overview**, select an **Output** and a **Video source**, then choose **Start camera**.
3. In OBS, add a **Video Capture Device** and select the virtual camera. In Google Meet, open **Settings → Video → Camera** and select the same name.
4. To add or rename an output, open **Virtual cameras**. Reopen the camera picker in your other apps after Windows registers a new name.

**Closing the window keeps sharing by default.** Click the tray icon to reopen the window, or right-click it and choose **Exit** to stop sharing and fully close the utility. You can change this behavior in **Settings**. The preview pauses while the window is hidden.

## Compatibility and capture tips

- Designed for **Windows 10 or 11 x64**. Physical inputs use Windows Media Foundation. Virtual outputs work with 64-bit DirectShow-compatible apps and browsers. Select audio separately in each app.
- The resolution list comes from the input's Windows driver. A 4K30-capable input can expose **3840 × 2160 at 30 fps**, subject to the capture card, incoming HDMI signal, and USB connection.
- When several outputs share one device, start the feed that needs the highest input quality first. Its mode determines the physical capture, while each virtual output can use its own profile.
- If an input cannot open, release it in the other app, check Windows camera permissions for desktop apps, and try **Refresh inputs**.
- Camera names and profiles persist across upgrades. Use **Exit** from the tray before upgrading or uninstalling. Then reopen the apps that use the cameras so they load the current driver.

## Build from source

Use CMake 3.24 or later, Visual Studio with the Desktop development with C++ workload, and a Windows SDK. In a Visual Studio developer shell:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix build/package
ISCC.exe installer\FoniasCapture.iss
```

The last command uses Inno Setup and creates `build\Fonias-Capture-Setup-win-x64.exe`. The smoke test checks simultaneous DirectShow clients with synthetic video, without system-wide camera registration. [Inno Setup downloads](https://jrsoftware.org/inno-setup/downloads)

## Design and credits

The logo, app icon, colors, and UI assets come from the Fonias Capture Utility brand kit. [View the brand board](assets/readme/brand-board.png)

The app includes Microsoft's DirectShow Base Classes under MIT and embeds Inter and a Simplified Chinese UI subset derived from Noto Sans CJK under the SIL Open Font License. The installer includes these notices. [DirectShow license](third_party/directshow/LICENSE) · [Inter license](assets/fonts/LICENSE.txt) · [Noto CJK license](assets/fonts/Noto-CJK-OFL.txt)
