# Rhiforge Pong (Android)

Touch Pong on the RhiForge Vulkan and OpenGL ES backends, for `arm64-v8a` and `armeabi-v7a`.
All sound effects and the music are synthesized while the game runs.

## Needs

- Android SDK with platform 35, an NDK (r27 or newer) and CMake 3.22.1 (Android Studio: SDK Manager)
- JDK 17 or newer
- `external/SDL3` (copy it from TitanForge)
- For Vulkan: `external/Vulkan-Headers` and `external/VulkanMemoryAllocator` (copy from TitanForge; downloaded if missing)

## Build and install (from this folder)

```powershell
$env:ANDROID_HOME = "$env:LOCALAPPDATA\Android\Sdk"
.\gradlew.bat assembleDebug
adb install -r app\build\outputs\apk\debug\app-debug.apk
```

macOS / Linux: `export ANDROID_HOME=...`, then `sh gradlew assembleDebug`.

Use `assembleRelease` for a faster build. `-Pabis=arm64-v8a` builds one ABI, `-PndkVersion=...` picks an NDK.

## Play

Drag to move your paddle; in 2-player mode each half of the screen controls its own side. First to 11,
win by 2. Back pauses, then goes to the menu, then quits. The menu switches between Vulkan and OpenGL.

## Lifecycle

| Event | What the game does |
|---|---|
| Entering background | pauses, saves the match, stops audio, releases the swapchain surface |
| Foreground | resumes audio and rebuilds the surface (retries until Android provides it); the match stays paused |
| Focus lost (notification shade, call) | pauses |
| Low memory | saves and frees the vertex list |
| Terminating / killed later | the match is restored from the saved file at next launch |
| GL context lost | rebuilds the renderer |

Logs: `adb logcat -s SDL SDL/APP`
