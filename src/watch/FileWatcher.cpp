// Recursive file watcher. See Watch.h.
//
// OVERFLOW / RESCAN CONVENTION
//   If Windows drops events (ERROR_NOTIFY_ENUM_DIR, or a completed read with 0 bytes, which is
//   how a buffer overflow is reported), PollChanges() returns the root path EXACTLY as it was
//   passed to Start() (same string). The app must treat that entry as "rescan everything"
//   (e.g. run ReconcilePreview) instead of as a single file. The same happens once if the watch
//   itself fails (root deleted/renamed, network share gone); in that case Running() becomes false.
//   The root entry, when present, is always the first element of the returned vector.
#include "watch/Watch.h"

#ifdef _WIN32

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

namespace gitp4 {

namespace {

std::wstring Widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n);
    return out;
}

std::string Narrow(const wchar_t* s, size_t len) {
    if (len == 0) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, static_cast<int>(len), &out[0], n, nullptr, nullptr);
    return out;
}

using Clock = std::chrono::steady_clock;

}  // namespace

struct FileWatcher::Impl {
    std::string rootReport;  // exactly what Start() got: reported on overflow
    std::wstring rootJoin;   // root without trailing separators, used to build full paths
    HANDLE dir = INVALID_HANDLE_VALUE;
    HANDLE stopEvent = nullptr;
    std::thread thread;
    std::atomic<bool> running{false};

    std::mutex mu;
    std::unordered_map<std::string, Clock::time_point> pending;  // path -> last event time

    void Touch(const std::string& path) {
        std::lock_guard<std::mutex> lock(mu);
        pending[path] = Clock::now();
    }

    void Run() {
        // DWORD-aligned 64 KB buffer (FILE_NOTIFY_INFORMATION requires DWORD alignment;
        // 64 KB is also the maximum for network shares).
        std::vector<DWORD> buffer(64 * 1024 / sizeof(DWORD));
        const DWORD bufBytes = static_cast<DWORD>(buffer.size() * sizeof(DWORD));
        const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                             FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;

        OVERLAPPED ov;
        ZeroMemory(&ov, sizeof(ov));
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ov.hEvent) {
            Touch(rootReport);
            running = false;
            return;
        }

        for (;;) {
            ResetEvent(ov.hEvent);
            if (!ReadDirectoryChangesW(dir, buffer.data(), bufBytes, TRUE, filter, nullptr, &ov, nullptr)) {
                Touch(rootReport);  // watch failed: ask for a full rescan once
                break;
            }
            HANDLE handles[2] = {ov.hEvent, stopEvent};
            const DWORD w = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            if (w != WAIT_OBJECT_0) {
                // Stop requested (or wait failure): cancel the pending read and wait for it.
                CancelIoEx(dir, &ov);
                DWORD ignored = 0;
                GetOverlappedResult(dir, &ov, &ignored, TRUE);
                break;
            }
            DWORD bytes = 0;
            if (!GetOverlappedResult(dir, &ov, &bytes, FALSE)) {
                const DWORD err = GetLastError();
                if (err == ERROR_NOTIFY_ENUM_DIR) {
                    Touch(rootReport);  // too many changes: rescan, keep watching
                    continue;
                }
                if (err == ERROR_OPERATION_ABORTED) break;
                Touch(rootReport);  // root removed / share gone etc.
                break;
            }
            if (bytes == 0) {
                Touch(rootReport);  // buffer overflow: events lost
                continue;
            }

            const unsigned char* base = reinterpret_cast<const unsigned char*>(buffer.data());
            size_t offset = 0;
            std::vector<std::string> paths;
            for (;;) {
                if (offset + sizeof(FILE_NOTIFY_INFORMATION) > bytes) break;
                const FILE_NOTIFY_INFORMATION* info =
                    reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(base + offset);
                const size_t nameLen = info->FileNameLength / sizeof(WCHAR);
                std::wstring full = rootJoin;
                full += L'\\';
                full.append(info->FileName, nameLen);
                paths.push_back(Narrow(full.data(), full.size()));
                if (info->NextEntryOffset == 0) break;
                offset += info->NextEntryOffset;
            }
            if (!paths.empty()) {
                std::lock_guard<std::mutex> lock(mu);
                const auto now = Clock::now();
                for (auto& p : paths) pending[p] = now;
            }
        }
        CloseHandle(ov.hEvent);
        running = false;
    }

    void Stop() {
        if (thread.joinable()) {
            SetEvent(stopEvent);
            thread.join();
        }
        if (dir != INVALID_HANDLE_VALUE) {
            CloseHandle(dir);
            dir = INVALID_HANDLE_VALUE;
        }
        if (stopEvent) {
            CloseHandle(stopEvent);
            stopEvent = nullptr;
        }
        running = false;
    }
};

FileWatcher::FileWatcher() : impl_(new Impl) {}
FileWatcher::~FileWatcher() { Stop(); }

bool FileWatcher::Start(const std::string& root) {
    Stop();
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->pending.clear();
    }
    std::wstring w = Widen(root);
    if (w.empty()) return false;
    for (auto& c : w) if (c == L'/') c = L'\\';
    // Strip trailing separators, but keep "C:\" intact.
    while (w.size() > 1 && w.back() == L'\\' && !(w.size() == 3 && w[1] == L':')) w.pop_back();

    HANDLE dir = CreateFileW(w.c_str(), FILE_LIST_DIRECTORY,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (dir == INVALID_HANDLE_VALUE) return false;
    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent) {
        CloseHandle(dir);
        return false;
    }

    impl_->rootReport = root;
    impl_->rootJoin = w;
    if (!impl_->rootJoin.empty() && impl_->rootJoin.back() == L'\\') impl_->rootJoin.pop_back();  // "C:\" -> "C:"
    impl_->dir = dir;
    impl_->stopEvent = stopEvent;
    impl_->running = true;
    Impl* impl = impl_.get();
    impl_->thread = std::thread([impl] { impl->Run(); });
    return true;
}

void FileWatcher::Stop() {
    if (impl_) impl_->Stop();
}

bool FileWatcher::Running() const { return impl_ && impl_->running; }

std::vector<std::string> FileWatcher::PollChanges(int debounceMs) {
    std::vector<std::string> ready;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        const auto cutoff = Clock::now() - std::chrono::milliseconds(debounceMs < 0 ? 0 : debounceMs);
        for (auto it = impl_->pending.begin(); it != impl_->pending.end();) {
            if (it->second <= cutoff) {
                ready.push_back(it->first);
                it = impl_->pending.erase(it);
            } else {
                ++it;
            }
        }
    }
    bool rescan = false;
    std::vector<std::string> out;
    out.reserve(ready.size());
    for (auto& p : ready) {
        if (p == impl_->rootReport) { rescan = true; continue; }
        const DWORD attrs = GetFileAttributesW(Widen(p).c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) continue;
        out.push_back(std::move(p));  // a file, or gone (deleted / renamed away): report it
    }
    std::sort(out.begin(), out.end());
    if (rescan) out.insert(out.begin(), impl_->rootReport);
    return out;
}

}  // namespace gitp4

#else  // !_WIN32 : no-op implementation

namespace gitp4 {

struct FileWatcher::Impl {};

FileWatcher::FileWatcher() : impl_(new Impl) {}
FileWatcher::~FileWatcher() = default;
bool FileWatcher::Start(const std::string& /*root*/) { return false; }
void FileWatcher::Stop() {}
bool FileWatcher::Running() const { return false; }
std::vector<std::string> FileWatcher::PollChanges(int /*debounceMs*/) { return {}; }

}  // namespace gitp4

#endif
