# Fonias Capture Utility

Fonias lets OBS Studio, Google Meet, and other compatible apps read your camera and capture-card feeds at the same time. It starts with **Fonias Virtual Camera 1** and **Fonias Virtual Camera 2**. Each virtual camera can serve multiple apps, and several virtual cameras can share one physical input.

[Download the Windows x64 installer from GitHub Releases](https://github.com/heltonfonias/Fonias-Capture-Utility/releases/latest).

## Set up and share

1. Run `Fonias-Capture-Setup-win-x64.exe` and accept the Windows administrator prompt. Close the Fonias utility before upgrading. The installer registers the cameras and creates a **Fonias Capture** shortcut in the Start menu. Saved input assignments carry over. Reopen camera clients after upgrading so they load the new driver.
2. Open **Fonias Capture** from Start. Release the physical inputs in OBS and other apps, then select a virtual camera in Fonias, pick its **Capture device**, choose its video settings, and click **Start feed**. Repeat for any other feeds you need.
3. In any OBS instance, add or edit a **Video Capture Device** and select the Fonias virtual camera. In Google Meet, allow camera access and select the same device under **Settings → Video → Camera**. Reopen the camera picker or app after installing or adding devices.
4. Use **Add camera** to create additional Windows cameras up to **Fonias Virtual Camera 16**. Windows requests administrator approval when adding a device. Select the same input on several cameras to give it different output profiles, or pick different inputs for independent feeds.
5. Select a camera and click **Rename** to change its name in Windows. Approve the administrator prompt and reopen the camera picker in your apps.

Keep Fonias open while sharing. The same Fonias camera can be opened by several OBS instances and compatible browsers simultaneously. Available CPU, memory bandwidth, and the apps themselves determine how many sessions run smoothly. Choose audio inputs separately in each app.

## Video settings

- Pick a capture device first. Fonias lists the resolutions and matching frame rates the Windows driver reports for that device, including fractional rates. For an HD60 X reporting 4K, choose **3840 × 2160** and **30 fps**. The capture card's output depends on the HDMI input and USB connection.
- Choose **NV12**, **YUY2**, or **RGB24** for each virtual camera. Stop its feed to edit settings, then reopen the camera source in each app to negotiate the new profile. In OBS, use matching **Custom** resolution and FPS to request a specific mode. Google Meet applies its own send-resolution settings.
- The first running feed for a physical device selects the closest supported input mode. Additional feeds share that capture while scaling to their own output profiles. Start the feed with the highest desired input quality first when sharing a physical device. The detail below the preview shows the current input size and frame rate.
- Fonias runs on Windows 10/11 x64. Inputs come from Media Foundation and outputs appear in 64-bit apps and browsers that accept DirectShow cameras. An inactive feed displays black in clients.
- Click **Hide preview** to stop reading and rendering the preview in Fonias while the feeds continue sharing. When shown, the preview is scaled to its display size with bilinear filtering.

## Saved settings and startup

Fonias saves the selected input, resolution, frame rate, output format, and on/off state for each camera when you change them. Camera names are saved in Windows. After you reopen Fonias, it resumes the feeds that were running when the app closed. A missing device or an unavailable saved mode stays saved until you reconnect the device or choose a different mode. Use **Start with Windows** if you also want Fonias to reopen automatically at sign-in.

If Fonias cannot open an input, check whether another app is holding the physical device and whether Windows allows desktop apps to access cameras. Use **Refresh inputs** after connecting a device.

To remove Fonias and its virtual cameras, close apps using the cameras and uninstall **Fonias Capture** from **Settings → Apps → Installed apps**.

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
