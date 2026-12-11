# Fonias Capture Utility

Fonias Capture Utility lets OBS Studio, Google Meet, and other compatible apps read your camera and capture-card feeds at the same time. It starts with **Fonias Virtual Camera 1** and **Fonias Virtual Camera 2**. Each virtual camera can serve multiple apps, and several virtual cameras can share one physical input.

[Download the Windows x64 installer from GitHub Releases](https://github.com/heltonfonias/Fonias-Capture-Utility/releases/latest).

## Set up and share

1. Run `Fonias-Capture-Setup-win-x64.exe` and accept the Windows administrator prompt. Exit **Fonias Capture Utility** before upgrading. If it is in the tray, right-click its icon and choose **Exit**. The installer registers the cameras and adds **Fonias Capture Utility** to the Start menu. Saved input assignments carry over.
2. Open **Fonias Capture Utility** from Start. Release the physical inputs in OBS and other apps. In **Overview**, pick a virtual camera under **Output**, choose its **Video source**, then click **Start camera**.
3. In any OBS instance, add or edit a **Video Capture Device** and select the Fonias virtual camera. In Google Meet, allow camera access and select the same device under **Settings → Video → Camera**. Reopen the camera picker or app after installing or adding devices.
4. In **Virtual cameras**, use **Add camera** to create additional Windows cameras up to **Fonias Virtual Camera 16**. Windows requests administrator approval when adding a device. Select the same input on several cameras to give it different output profiles, or pick different inputs for independent feeds.
5. Select a camera in **Virtual cameras** and click **Rename** to change its name in Windows. Approve the administrator prompt and reopen the camera picker in your apps.

Keep Fonias Capture Utility running while sharing. Several OBS instances and compatible browsers can open the same virtual camera simultaneously. Available CPU, memory bandwidth, and the apps themselves determine how many sessions run smoothly. Choose audio inputs separately in each app.

## Video settings

- In **Video sources**, pick a capture device. Fonias Capture Utility lists the resolutions and matching frame rates the Windows driver reports for that device, including fractional rates. For an HD60 X reporting 4K, choose **3840 × 2160** and **30 fps**. The capture card's output depends on the HDMI input and USB connection.
- Choose **NV12**, **YUY2**, or **RGB24** for each virtual camera. Stop its feed to edit settings, then reopen the camera source in each app to negotiate the new profile. In OBS, use matching **Custom** resolution and FPS to request a specific mode. Google Meet applies its own send-resolution settings.
- The first running feed for a physical device selects the closest supported input mode. Additional feeds share that capture while scaling to their own output profiles. Start the feed with the highest desired input quality first when sharing a physical device. The detail below the preview shows the current input size and frame rate.
- Fonias Capture Utility runs on Windows 10/11 x64. Inputs come from Media Foundation and outputs appear in 64-bit apps and browsers that accept DirectShow cameras. An inactive feed displays black in clients.
- Click **Hide preview** to stop preview processing while the feeds continue sharing. When shown, the preview is scaled to its display size with bilinear filtering.

## Saved settings and startup

Fonias Capture Utility saves each camera's input, resolution, frame rate, output format, and on/off state as you change them. Windows saves camera names. When you reopen the utility, it resumes the feeds that were running. A missing device or an unavailable mode stays saved until you reconnect the device or select another mode. Use **Start with Windows** to reopen the utility at sign-in.

If Fonias cannot open an input, check whether another app is holding the physical device and whether Windows allows desktop apps to access cameras. Use **Refresh inputs** after connecting a device.

Enable **Settings → Keep running in the tray** to keep your feeds sharing after you close the window. Click the tray icon to reopen the window, or right-click it and choose **Exit** to stop the app. The preview pauses while the window is hidden.

To uninstall, exit **Fonias Capture Utility**, close apps using the cameras, and select **Fonias Capture Utility** in **Settings → Apps → Installed apps**.

## Build and verify

Build with CMake 3.24 or later, Visual Studio with the C++ desktop workload, and the Windows SDK. From a Visual Studio developer shell with CMake on `PATH`:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix build/package
ISCC.exe installer\FoniasCapture.iss
```

The last command uses [Inno Setup 6.7](https://jrsoftware.org/inno-setup/downloads) and writes the single installer to `build\Fonias-Capture-Setup-win-x64.exe`.

The smoke test uses a separate producer process and five DirectShow graphs across three virtual cameras. It checks that clients get the right video, a saved profile is offered first, two virtual cameras can share one input, and stopped outputs return to black. It runs without system-wide camera registration. To probe the first detected physical device, release it in other apps and run `build\Release\FoniasSmokeTest.exe --hardware`.

The vendored DirectShow Base Classes come from Microsoft's [Windows classic samples](https://github.com/microsoft/Windows-classic-samples/tree/434f6002bdf9cf9829406c3ff2b33387982d6168/Samples/Win7Samples/multimedia/directshow/baseclasses). Their MIT notice is included in the release. Two declarations were updated for current MSVC.

The logo, app icon, colors, and line icons come from the supplied Fonias Capture Utility brand kit. The app embeds [Inter 4.1](https://rsms.me/inter/download/) under the SIL Open Font License.
