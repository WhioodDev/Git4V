# Building GitP4 with the real Perforce backend (P4API)

Without `P4API_ROOT` GitP4 builds with the mock backend only. To talk to the real server
you need the Perforce C++ API plus OpenSSL. These steps are for Windows 11 x64 with Visual Studio 2026.

## 1. Download the P4API

From `https://ftp.perforce.com/perforce/r26.1/bin.ntx64/` download the **static, release,
Visual Studio 2022, OpenSSL 3** build of the API (`p4api_vs2022_static_openssl3.zip`, or
whatever `p4api_vs2022_static*.zip` that folder lists). VS 2022 libraries link fine with
VS 2026 because the MSVC v14x toolsets stay binary compatible.

Extract it into the project so that you end up with:

```
third_party/p4api/p4api-2026.1.3141402-vs2022_static/
    include/p4/clientapi.h ...
    lib/libclient.lib librpc.lib libsupp.lib libp4api.lib libp4script*.lib
    sample/ ...
```

Don't use the `_dyn` (/MD) or `_vsdebug` (debug CRT) variants unless you also change
`P4API_RUNTIME` (see "CRT" below).

## 2. OpenSSL 3.x (not included in the API zip)

The 2026.1 API was built against **OpenSSL 3.5**. Use a 3.x static build that uses the same CRT
(/MT). The easiest way to get one is vcpkg:

```
git clone https://github.com/microsoft/vcpkg C:\dev\vcpkg
C:\dev\vcpkg\bootstrap-vcpkg.bat
C:\dev\vcpkg\vcpkg install openssl:x64-windows-static
```

This gives `C:\dev\vcpkg\installed\x64-windows-static\lib\libssl.lib` and `libcrypto.lib`.
If OpenSSL is not found, configure stops with an error that tells you what to do.

## 3. Configure and build

From a "Developer PowerShell for VS 2026" (or any shell where cmake can find VS):

```
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 ^
      -DP4API_ROOT=third_party/p4api/p4api-2026.1.3141402-vs2022_static ^
      -DOPENSSL_ROOT=C:/dev/vcpkg/installed/x64-windows-static
cmake --build build --config Release
```

If your CMake doesn't know the VS 2026 generator name, run `cmake --help` and use the
name it lists. You can also leave out `-G` and CMake will pick the newest VS it finds.

Optional cache variables (see `cmake/P4API.cmake`):

| variable        | default         | meaning |
|-----------------|-----------------|---------|
| `P4API_SCRIPT`  | `STUB`          | `STUB` = libclient librpc libsupp libp4script_cstub (no client-side Extensions). `COMBINED` = libp4api only (what the API's sample links). `FULL` = libclient librpc libsupp + all libp4script* libs. If STUB fails to link with unresolved externals, try `COMBINED`, then `FULL`. |
| `P4API_RUNTIME` | `MultiThreaded` | The MSVC CRT that the API zip uses. CMake forces it onto **every** target. |
| `OPENSSL_ROOT`  | (empty)         | The folder that contains `lib/libssl.lib` and `lib/libcrypto.lib`. |

### CRT (Debug vs Release)

The `*_static` API uses `/MT`. If you mix CRTs you get `LNK2038: mismatch detected for 'RuntimeLibrary'`.
The CMake file forces `/MT` on all targets, including in the Debug configuration.

If you want a real debug CRT, download the `*_static_vsdebug` zip and pass
`-DP4API_RUNTIME=MultiThreadedDebug`. vcpkg's `x64-windows-static` already has debug
OpenSSL libs in `debug/lib`, so point `OPENSSL_ROOT` at `.../x64-windows-static/debug` in that case.

## 4. Runtime requirements

GitP4 uses the normal Perforce environment and never asks for a password:

* `P4PORT`, `P4USER`, `P4CLIENT` must be set through `p4 set` (registry), environment variables or a
  `P4CONFIG` file. P4V keeps its connection settings in its own storage and doesn't always
  write them to the registry, so check with `p4 set` in a terminal:
  ```
  p4 set P4PORT=ssl:<server>:<port>
  p4 set P4USER=<user>
  p4 set P4CLIENT=_262667_DESKTOP
  ```
  If you use P4CONFIG, the file is looked up from the process's working directory. Start
  GitP4 from inside the workspace, or use `p4 set` instead.
* SSL trust: the server fingerprint has to be in the p4trust file. Run `p4 trust` once (P4V shares
  that file).
* Login: log in with P4V or run `p4 login`. P4V and p4 share the tickets file. If there is no valid ticket, Connect reports
  "Not logged in - log in with P4V or run `p4 login`".
* Unicode server: the backend uses `P4CHARSET` if it is set, otherwise `utf8`. All strings
  it hands to the UI are UTF-8.
