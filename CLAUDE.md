# Git4V - notes for Claude

Git-style Perforce client (C++17, Dear ImGui, Win32 + DX11). Vibecoded: say so in public-facing text.

## Build and test (Windows)
- Configure/build with the CMake from `build\CMakeCache.txt` (`CMAKE_COMMAND`), config `Debug`.
- Tests: `build\Debug\gitp4_tests.exe` (headless, mock backend). All must pass before a release.
- Close a running `Git4V.exe` before rebuilding, relaunch it afterwards.

## Shipping a new version (ask first!)
After finishing a change that users would notice (a feature, a fix, a UI change), **ask the user
whether to publish a new version**. Don't publish without a yes. Skip the question for changes
that don't affect users (tests, docs, refactors).

If they say yes:
1. Pick the next version and tell them which one (patch for fixes, minor for features, major for
   breaking changes). Current version: `GIT4V_VERSION_STR` in `src/app/version.h`.
2. Bump `src/app/version.h` (both `GIT4V_VERSION_STR` and `GIT4V_VERSION_RC`).
3. Run the tests (must pass), then commit and push to `main`.
4. Run `powershell -ExecutionPolicy Bypass -File tools\make_installer.ps1 -Publish`. It builds
   Release, builds `dist\Git4V-Setup.exe` (Inno Setup) and creates the GitHub release `v<version>`.
5. Tell the user the release link. Installed copies of Git4V see it via the in-app updater
   (`src/ui/Updater.cpp`: GitHub `releases/latest`, asset `Git4V-Setup.exe`, SHA-256 from the
   release's `digest`), which only works while the repo is public.

The release asset must be named exactly `Git4V-Setup.exe`, or the updater will refuse it.
