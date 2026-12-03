// Update check + one-click update. Asks the GitHub Releases API for the newest release, and if it is
// newer than this build downloads the installer asset (Git4V-Setup.exe), verifies its SHA-256
// against the digest GitHub reports for the asset, runs it silently (per-user install, no admin
// prompt) and quits so the installer can replace the files and restart the app.
// Network work runs on detached threads (WinHTTP is synchronous); the UI thread only reads the
// shared UpdateJob under its mutex from TickUpdate (once per frame), same pattern as TickAi.
#include "imgui.h"
#include "ui/Actions.h"
#include "ui/UiCommon.h"

#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>

#include "app/version.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>
#pragma comment(lib, "bcrypt.lib")
#endif

namespace gitp4 {

namespace {
constexpr const char* kRepoApi = "https://api.github.com/repos/WhioodDev/Git4V/releases/latest";
constexpr const char* kAssetName = "Git4V-Setup.exe";
}  // namespace

struct UpdateJob {
    bool download = false;
    bool silent = true;
    std::mutex m;
    bool done = false;
    bool ok = false;
    std::string error;
    ReleaseInfo release;    // check result
    std::string installer;  // download result: path of the verified installer
};

namespace ui {

// ---------------------------------------------------------------------------------------
// pure helpers (tested)
// ---------------------------------------------------------------------------------------
static std::vector<int> VersionParts(const std::string& v) {
    std::vector<int> parts;
    size_t i = 0;
    while (i < v.size() && (v[i] == 'v' || v[i] == 'V')) ++i;
    int cur = 0;
    bool any = false;
    for (; i < v.size(); ++i) {
        if (v[i] >= '0' && v[i] <= '9') {
            cur = cur * 10 + (v[i] - '0');
            any = true;
        } else if (v[i] == '.') {
            parts.push_back(cur);
            cur = 0;
            any = false;
        } else {
            break;  // "1.2.3-beta": ignore the suffix
        }
    }
    if (any) parts.push_back(cur);
    return parts;
}

bool IsNewerVersion(const std::string& latest, const std::string& current) {
    const auto a = VersionParts(latest), b = VersionParts(current);
    if (a.empty()) return false;
    for (size_t i = 0; i < std::max(a.size(), b.size()); ++i) {
        const int x = i < a.size() ? a[i] : 0, y = i < b.size() ? b[i] : 0;
        if (x != y) return x > y;
    }
    return false;
}

static bool JsonString(const std::string& json, const std::string& key, size_t from, std::string& out, size_t* at = nullptr) {
    const std::string needle = "\"" + key + "\"";
    size_t p = json.find(needle, from);
    if (p == std::string::npos) return false;
    p = json.find(':', p + needle.size());
    if (p == std::string::npos) return false;
    p = json.find('"', p);
    if (p == std::string::npos) return false;
    const size_t end = json.find('"', p + 1);
    if (end == std::string::npos) return false;
    out = json.substr(p + 1, end - p - 1);
    if (at) *at = p;
    return true;
}

bool ParseLatestRelease(const std::string& json, ReleaseInfo& out) {
    out = ReleaseInfo{};
    if (!JsonString(json, "tag_name", 0, out.tag)) return false;
    // The asset object lists "name" before "digest" and "browser_download_url".
    size_t at = 0;
    std::string name;
    for (size_t from = 0; JsonString(json, "name", from, name, &at); from = at + 1) {
        if (name != kAssetName) continue;
        std::string sha;
        if (!JsonString(json, "digest", at, sha) || sha.rfind("sha256:", 0) != 0) return false;  // no digest: refuse
        if (!JsonString(json, "browser_download_url", at, out.url)) return false;
        out.sha256 = sha.substr(7);
        return out.url.rfind("https://github.com/", 0) == 0 && out.sha256.size() == 64;
    }
    return false;
}

static double UpdNow() { return ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0; }

const char* CurrentVersion() { return GIT4V_VERSION_STR; }

#ifdef _WIN32
// ---------------------------------------------------------------------------------------
// network + hashing
// ---------------------------------------------------------------------------------------
namespace {

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

bool HttpGet(const std::string& url, std::string& body, std::string& err, size_t maxBytes) {
    struct Handle {
        HINTERNET h;
        ~Handle() { if (h) WinHttpCloseHandle(h); }
    };
    const std::wstring wurl = Widen(url);
    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        err = "bad update URL";
        return false;
    }
    Handle session{WinHttpOpen(L"Git4V-updater/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) { err = "network unavailable"; return false; }
    WinHttpSetTimeouts(session.h, 10000, 10000, 20000, 60000);
    Handle connect{WinHttpConnect(session.h, host, uc.nPort, 0)};
    if (!connect.h) { err = "couldn't connect"; return false; }
    Handle request{WinHttpOpenRequest(connect.h, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      WINHTTP_FLAG_SECURE)};
    if (!request.h) { err = "couldn't open request"; return false; }
    static const wchar_t kHeaders[] = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
    if (!WinHttpSendRequest(request.h, kHeaders, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr)) {
        err = "no response from the update server";
        return false;
    }
    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_FLAG_NUMBER | WINHTTP_QUERY_STATUS_CODE, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &sz, WINHTTP_NO_HEADER_INDEX);
    if (status == 404) { err = "no release published yet"; return false; }
    if (status != 200) { err = "update server answered " + std::to_string(status); return false; }
    body.clear();
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request.h, &avail) || avail == 0) break;
        std::string chunk(avail, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request.h, chunk.data(), avail, &read) || read == 0) break;
        body.append(chunk.data(), read);
        if (body.size() > maxBytes) { err = "download too large"; return false; }
    }
    return true;
}

std::string Sha256Hex(const std::string& data) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string hex;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
            unsigned char digest[32] = {};
            if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()), 0) == 0 &&
                BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
                static const char* kHex = "0123456789abcdef";
                for (unsigned char c : digest) { hex += kHex[c >> 4]; hex += kHex[c & 15]; }
            }
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return hex;
}

}  // namespace
#endif

// ---------------------------------------------------------------------------------------
// UI-thread side
// ---------------------------------------------------------------------------------------
void CheckForUpdates(AppState& st, bool silent) {
#ifdef _WIN32
    if (!st.updatesEnabled || st.updateJob || st.update == UpdateStatus::Downloading) return;
    auto job = std::make_shared<UpdateJob>();
    job->silent = silent;
    st.updateJob = job;
    st.update = UpdateStatus::Checking;
    st.lastUpdateCheck = UpdNow();
    std::thread([job] {
        std::string body, err;
        ReleaseInfo info;
        const bool got = HttpGet(kRepoApi, body, err, 1 << 20);
        std::lock_guard<std::mutex> lock(job->m);
        if (!got) job->error = err;
        else if (!ParseLatestRelease(body, info)) job->error = "latest release has no verified installer";
        else { job->ok = true; job->release = info; }
        job->done = true;
    }).detach();
#else
    (void)st; (void)silent;
#endif
}

void InstallUpdate(AppState& st) {
#ifdef _WIN32
    if (!st.updatesEnabled || st.update != UpdateStatus::Available || st.updateJob) return;
    if ((st.backend && st.backend->Busy()) || st.writeOpsInFlight > 0) {
        ShowToast(st, "Wait for Perforce to finish, then update.", true);
        return;
    }
    auto job = std::make_shared<UpdateJob>();
    job->download = true;
    job->release = st.updateRelease;
    st.updateJob = job;
    st.update = UpdateStatus::Downloading;
    std::thread([job] {
        std::string body, err;
        const bool got = HttpGet(job->release.url, body, err, 200u << 20);
        std::lock_guard<std::mutex> lock(job->m);
        if (!got) {
            job->error = err;
        } else if (Sha256Hex(body) != job->release.sha256) {
            job->error = "downloaded installer failed its checksum - not installed";
        } else {
            wchar_t tmp[MAX_PATH] = {};
            GetTempPathW(MAX_PATH, tmp);
            const std::wstring path = std::wstring(tmp) + L"Git4V-Setup-update.exe";
            HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            DWORD written = 0;
            if (f == INVALID_HANDLE_VALUE || !WriteFile(f, body.data(), static_cast<DWORD>(body.size()), &written, nullptr) ||
                written != body.size()) {
                job->error = "couldn't save the installer";
            } else {
                job->ok = true;
                const int n = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
                job->installer.assign(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
                WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, job->installer.data(), n, nullptr, nullptr);
            }
            if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        }
        job->done = true;
    }).detach();
#else
    (void)st;
#endif
}

void TickUpdate(AppState& st) {
#ifdef _WIN32
    if (!st.updatesEnabled) return;
    // Once per start (after the first frames) and then every 6 hours while the app stays open.
    const double now = UpdNow();
    if (st.autoUpdate && !st.updateJob && st.update != UpdateStatus::Available && st.update != UpdateStatus::Downloading &&
        st.frame > 30 && (st.lastUpdateCheck < 0.0 || now - st.lastUpdateCheck > 6 * 3600.0))
        CheckForUpdates(st, true);
    if (!st.updateJob) return;
    std::shared_ptr<UpdateJob> job = st.updateJob;
    std::unique_lock<std::mutex> lock(job->m);
    if (!job->done) return;
    st.updateJob.reset();
    if (!job->ok) {
        st.update = job->download ? UpdateStatus::Available : UpdateStatus::Failed;
        st.updateError = job->error;
        if (job->download || !job->silent) ShowToast(st, "Update: " + job->error, true);
        return;
    }
    if (!job->download) {
        st.updateError.clear();
        if (IsNewerVersion(job->release.tag, CurrentVersion())) {
            st.update = UpdateStatus::Available;
            st.updateRelease = job->release;
            ShowToast(st, "Update available: " + job->release.tag);
        } else {
            st.update = UpdateStatus::UpToDate;
            if (!job->silent) ShowToast(st, "Git4V is up to date");
        }
        return;
    }
    // Downloaded + verified: run the installer silently and quit so it can replace the files.
    const std::wstring path = Widen(job->installer);
    lock.unlock();
    HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), L"/SILENT /SUPPRESSMSGBOXES /CLOSEAPPLICATIONS /NORESTART",
                                nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(r) <= 32) {
        st.update = UpdateStatus::Available;
        ShowToast(st, "Update: couldn't start the installer", true);
    } else {
        st.wantsQuit = true;
    }
#else
    (void)st;
#endif
}

}  // namespace ui
}  // namespace gitp4
