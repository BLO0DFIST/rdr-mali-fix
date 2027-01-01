# RDR Mali Fix

### 🇬🇧 **English** &nbsp;|&nbsp; [🇷🇺 Русский](README.ru.md)

Fixes the graphics of Red Dead Redemption (Android) on phones with Mali GPUs (Exynos, MediaTek, Tensor). No root, no PC.

| Before | After |
|---|---|
| ![before](docs/screenshots/before_people.png) | ![after](docs/screenshots/after_people.png) |
| ![before](docs/screenshots/before.png) | ![after](docs/screenshots/after.png) |

Lamp light, before (top) and after (bottom):

![lamp light](docs/screenshots/lamps_before_after.jpg)

## What it fixes

1. Characters, horses, wagons, the train and crates full of holes, speckled, see-through.
2. Dark and light staircase squares along the edges of lamp light indoors and around characters.

Switching the GPU driver or graphics settings does not remove them.

## Causes

1. The game draws a model in two passes: depth first, then color with a depth test. The Mali driver computes depth in the two passes with a tiny difference, so the model clips itself. The patch marks the vertex position output of every shader as `invariant`.
2. The Mali driver compresses the depth buffer (AFBC), and lighting at its edges gets corrupted blocks. The patch creates depth buffers without compression (`VK_EXT_image_compression_control`).

## Install

The app's interface is in Russian for now. The two buttons are:
- **«Исправить установленную игру»** — *Fix the installed game*
- **«Выбрать файл игры (.apk, .apks, .xapk) и установить с исправлением»** — *Pick the game file and install it with the fix*

1. Download `RDR_Mali_Fix_<version>.apk` from [Releases](../../releases) and install it.
2. If the game is installed, tap **Fix the installed game** (top button) and confirm the update in the system dialog. Saves are kept.
3. If the game is not installed, or the build is signed with its author's own key, tap **Pick the game file** (second button) and choose the game file (`.apk`, `.apks` or `.xapk`). The patcher installs it with the fix. For a build signed with its author's key, back up your progress and uninstall the game first.
4. On game start you will see "Patched by t.me/revkore".

About 3 GB of free space is needed; the patcher tells you if there is not enough.

**Rollback:** reinstall the original game file. Builds signed with the test key keep the same signature, so saves stay.

## What the app does

- It adds `librdx.so` (source: [`native/rdx.c`](native/rdx.c)) to the game's base APK. The library name in the manifest changes from `rdr` to `rdx`; `librdx.so` loads the game's own library unchanged and only adjusts shader and depth-buffer creation in Vulkan. It is active on Mali only.
- The base APK is rebuilt and signed with the public AOSP test key (forum builds of the game use it); the other parts are installed as they are.
- Official versions (Google Play, Netflix) are left alone. The game's protection and license check are not bypassed.
- Permissions: install apps (you confirm every install) and query installed apps (to find the game). There is no internet permission; the app does not go online.
- No game files are in this repository or its releases.

## Tested

- **Samsung Galaxy S21 Ultra** (Exynos 2100, Mali-G78, driver r38p0), Android 15, game 1.58.63226194 (Universal build): holes in models and lamp-light squares fixed. No FPS difference seen, but it was measured only on an overheated phone.
- **Xiaomi 13T Pro** (Dimensity 9200+, Immortalis-G715), game 1.58.63226194 ("full version with unlocked FPS" build), patcher 1.2: patch installed, models intact. Lamp light and FPS were not checked there.

## Not tested

Game versions 1.50 and 1.53, other Mali GPUs (G57, G68, G610, G710 and others). The fix does not depend on the game version, but it has not been run there. Please report in [Issues](../../issues): phone model, Android version, game version and build author, whether it helped. A screenshot of the patcher window shows the patcher version, phone, chip, Android and game version.

## Building

Needs the Android SDK (platform 35, build-tools 35), NDK r27, JDK 17+ and [apksig](https://maven.google.com/web/index.html#com.android.tools.build:apksig) 8.7.x. Paths are passed as variables, see the top of [`build.sh`](build.sh):

```bash
ANDROID_JAR=... BUILD_TOOLS=... NDK_BIN=... APKSIG_JAR=... JAVA_HOME=... bash build.sh
```

The APK is signed with your own key (`KEYSTORE`, created on first build). Releases here are signed with the author's key, so your build will not install over them without removing the patcher first.

Layout:
- `native/rdx.c` — the fix library.
- `app/` — the patcher app (Java, no Gradle). `app/assets/testkey.*` is the public AOSP test key.
- `tools/vulkan-layer/rdrfix.c` — the debug Vulkan layer used to find the causes (research only, not part of the release).

## License

[MIT](LICENSE), exceptions in [NOTICE](NOTICE). The public AOSP test key and the apksig library are Apache 2.0 (Android Open Source Project).

## Credit

If you use the fix in your own build, re-upload it or show it in a video, please link this repository or credit the author. Ready-made line for a description:

```
RDR Mali Fix by revkore — https://github.com/revkore/rdr-mali-fix
```

This is a request, not a condition: thanks to everyone who does it.

## Author

[revkore](https://github.com/revkore) · [t.me/revkore](https://t.me/revkore)
