# Git4V

> **Vibecoded:** this project was built almost entirely with AI (Claude), steered by a student who is learning as they go. Expect rough edges, read the code before you trust it with important work, and please back up anything that matters. Issues and PRs are welcome.

A git-style desktop client for Perforce (C++17, Dear ImGui, Win32 + DirectX 11).

Layout: `src/core` shared types + backend interface, `src/p4` real P4API backend, `src/mock`
fake backend, `src/ui` + `src/app/App.cpp` the interface, `src/watch` file watcher and
auto-checkout rules, `src/diff` line diff, `tests` headless tests.

Building: download the Perforce C++ API (P4API) from Perforce and unpack it into `third_party/p4api` (it is not included in this repo), then configure with CMake + vcpkg.

