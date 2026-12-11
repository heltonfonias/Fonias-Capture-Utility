# Fonias Capture Utility

Fonias lets OBS Studio and a second desktop app read your camera and second-PC video feeds at the same time. It opens each physical input once and publishes two independent Windows virtual cameras, **Fonias Camera** and **Fonias Second PC**.

[Download the Windows x64 ZIP from GitHub Releases](https://github.com/heltonfonias/Fonias-Capture-Utility/releases/latest).

## Set up

1. Extract the release ZIP and keep its executables and DLL together. Open `FoniasCaptureUtility.exe`.
2. Click **Install virtual cameras** and accept the Windows administrator prompt. Reopen any apps that already had their camera picker open.
3. Release the physical inputs in OBS and other apps. In OBS, disable the physical **Video Capture Device** sources or change them to the corresponding Fonias devices before starting the feeds.
4. Select the capture device for each feed in Fonias and click **Start feed**. Each feed needs its own input as listed by Windows. If the Elgato is carrying your second PC, select it under **Second PC input**.
5. In OBS, pick **Fonias Camera** or **Fonias Second PC** in **Video Capture Device**. In your other app, choose the same virtual camera names in its video settings. Keep Fonias open while sharing. For 1080p60 output, select **Custom** resolution/FPS in OBS and choose **1920×1080**, **60 FPS**, and **NV12**.

The utility is for Windows 10/11 x64. It takes inputs that Windows exposes through Media Foundation and provides outputs to 64-bit apps that accept DirectShow cameras. Apps that only accept Media Foundation cameras, including the Windows Camera app, may not list the outputs. The feeds carry video up to 1080p60. Choose an audio input separately in each app if you also need sound. An inactive feed displays black in clients.

If a feed says it cannot open the device, check whether another app is holding the physical device, then check Windows camera access for desktop apps. If a device was just connected, click **Refresh inputs**. Fonias remembers your assignments and starts capture when you click **Start feed**.

To remove the virtual cameras, close apps using them and run `FoniasCameraSetup.exe /uninstall` from the release folder.

## Build and verify

Build with CMake 3.24 or later, Visual Studio with the C++ desktop workload, and the Windows SDK. From a Visual Studio developer shell with CMake on `PATH`:

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix build/package
```

The smoke test uses a separate producer process and four DirectShow graphs. It checks that two clients per output receive the correct channel simultaneously and that stop returns each output to black. It runs without system-wide camera registration. To probe the first detected physical device, release it in other apps and run `build\Release\FoniasSmokeTest.exe --hardware`.

The vendored DirectShow Base Classes come from Microsoft's [Windows classic samples](https://github.com/microsoft/Windows-classic-samples/tree/434f6002bdf9cf9829406c3ff2b33387982d6168/Samples/Win7Samples/multimedia/directshow/baseclasses). Their MIT notice is included in the release. Two declarations were updated for current MSVC.
