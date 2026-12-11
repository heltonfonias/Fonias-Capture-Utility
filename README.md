# Fonias Capture Utility

Fonias lets OBS Studio, Google Meet, and other compatible apps read your camera and capture-card feeds at the same time. It starts with **Fonias Virtual Camera 1** and **Fonias Virtual Camera 2**. Each virtual camera can serve multiple apps, and several virtual cameras can share one physical input.

[Download the Windows x64 installer from GitHub Releases](https://github.com/heltonfonias/Fonias-Capture-Utility/releases/latest).

## Set up and share

1. Run `Fonias-Capture-Setup-win-x64.exe` and accept the Windows administrator prompt. If you are upgrading, close the previous Fonias app and any apps using its virtual cameras first. The installer registers the cameras and creates a **Fonias Capture** shortcut in the Start menu. Saved input assignments carry over.
2. Open **Fonias Capture** from Start. Release the physical inputs in OBS and other apps, then select a virtual camera in Fonias, pick its **Capture device**, choose its video settings, and click **Start feed**. Repeat for any other feeds you need.
3. In any OBS instance, add or edit a **Video Capture Device** and select the Fonias virtual camera. In Google Meet, allow camera access and select the same device under **Settings → Video → Camera**. Reopen the camera picker or app after installing or adding devices.
4. Use **Add camera** to create additional Windows cameras up to **Fonias Virtual Camera 16**. Windows requests administrator approval when adding a device. Select the same input on several cameras to give it different output profiles, or pick different inputs for independent feeds.

Keep Fonias open while sharing. The same Fonias camera can be opened by several OBS instances and compatible browsers simultaneously. Available CPU, memory bandwidth, and the apps themselves determine how many sessions run smoothly. Choose audio inputs separately in each app.

## Video settings

- Choose resolutions from **640×360** to **1920×1080**, rates of **24, 25, 30, 50, or 60 fps**, and **NV12, YUY2, or RGB24**.
- Fonias saves each camera's profile. Stop its feed to edit settings, then reopen the camera source in each app to negotiate the new profile. An app may request a different supported format. In OBS, use matching **Custom** resolution and FPS to request a specific mode. Google Meet applies its own send-resolution settings.
- The first running feed for a physical device selects the closest supported input mode. Additional feeds share that capture while scaling to their own output profiles. Start the feed with the highest desired input quality first when sharing a physical device. The detail below the preview shows the current input size and frame rate.
- Fonias runs on Windows 10/11 x64. Inputs come from Media Foundation and outputs appear in 64-bit apps and browsers that accept DirectShow cameras. An inactive feed displays black in clients.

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
