// AI commit summary: reads the staged files' diffs, plus the last few submitted changelist
// descriptions (as a house-style reference), and asks Google's Gemini API (free tier,
// aistudio.google.com) for a one-line commit summary. Opt-in: needs st.anthropicApiKey (the
// field name predates the switch to Gemini; it's just "the AI key" now) set in Settings, never
// called automatically. Network call runs on a detached thread (WinHTTP is synchronous); the UI
// thread only ever touches AiJob under its mutex, and only acts on the result from TickAi
// (called once per frame from App::Frame), same pattern as the backend's own Pump().
#include "ui/Actions.h"
#include "ui/UiCommon.h"

#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "diff/Diff.h"

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif

namespace gitp4 {
namespace ui {

namespace {

struct AiJob {
    int requestId = 0;
    std::mutex m;
    bool done = false;
    bool ok = false;
    std::string resultOrError;
};

std::shared_ptr<AiJob> g_keyJob;  // key test in flight
std::shared_ptr<AiJob> g_job;  // the in-flight (or just-finished) request; one at a time

#ifdef _WIN32
std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

// Unescapes one JSON string's content starting right after its opening quote; advances `i`
// past the closing quote. Handles the standard escapes, \uXXXX included (BMP only - fine for
// plain commit-message prose, which is all this ever has to read).
std::string JsonUnescapeString(const std::string& s, size_t& i) {
    std::string out;
    while (i < s.size() && s[i] != '"') {
        char c = s[i++];
        if (c == '\\' && i < s.size()) {
            char e = s[i++];
            switch (e) {
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u':
                    if (i + 4 <= s.size()) {
                        unsigned cp = static_cast<unsigned>(std::strtoul(s.substr(i, 4).c_str(), nullptr, 16));
                        i += 4;
                        if (cp < 0x80) {
                            out += static_cast<char>(cp);
                        } else if (cp < 0x800) {
                            out += static_cast<char>(0xC0 | (cp >> 6));
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                        } else {
                            out += static_cast<char>(0xE0 | (cp >> 12));
                            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                            out += static_cast<char>(0x80 | (cp & 0x3F));
                        }
                    }
                    break;
                default: out += e; break;
            }
        } else {
            out += c;
        }
    }
    if (i < s.size()) ++i;  // closing quote
    return out;
}

// Pulls Gemini's reply out of generateContent's own response shape (fixed and documented:
// {"candidates":[{"content":{"parts":[{"text":"..."}]}}]} or {"error":{"message":"..."}}). Both
// shapes put the text/message we want behind the first "text"/"message" key in the body, so
// this scan works for either without caring about the surrounding nesting. This is not a
// general JSON parser - it reports a parse error rather than guessing when it doesn't recognise
// what it sees.
bool ExtractResponseText(const std::string& body, std::string& outText, std::string& outErr) {
    size_t errPos = body.find("\"error\"");
    if (errPos != std::string::npos) {
        size_t msgKey = body.find("\"message\"", errPos);
        if (msgKey != std::string::npos) {
            size_t q = body.find('"', msgKey + 9);
            if (q != std::string::npos) {
                ++q;
                outErr = JsonUnescapeString(body, q);
                return false;
            }
        }
        outErr = "the API reported an error";
        return false;
    }
    size_t textKey = body.find("\"text\"");
    if (textKey == std::string::npos) {
        outErr = "unexpected response (no text field)";
        return false;
    }
    size_t colon = body.find(':', textKey + 6);
    size_t q = colon == std::string::npos ? std::string::npos : body.find('"', colon);
    if (q == std::string::npos) {
        outErr = "unexpected response";
        return false;
    }
    ++q;
    outText = JsonUnescapeString(body, q);
    return true;
}

// Posts `body` as JSON to https://host/path (the caller folds any auth into path, e.g. Gemini's
// "?key=..." query parameter). Runs entirely on the calling (background) thread; WinHTTP's
// blocking calls are fine there.
bool HttpsPost(const std::wstring& host, const std::wstring& path, const std::string& body,
               std::string& outResponse, std::string& outErr) {
    struct Handle {
        HINTERNET h = nullptr;
        ~Handle() {
            if (h) WinHttpCloseHandle(h);
        }
    };
    Handle session{WinHttpOpen(L"GitP4/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) {
        outErr = "could not start a network session";
        return false;
    }
    WinHttpSetTimeouts(session.h, 10000, 10000, 20000, 30000);

    Handle connect{WinHttpConnect(session.h, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!connect.h) {
        outErr = "could not reach the Gemini API (generativelanguage.googleapis.com)";
        return false;
    }

    Handle request{WinHttpOpenRequest(connect.h, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    if (!request.h) {
        outErr = "could not open the request";
        return false;
    }

    static const wchar_t kHeaders[] = L"content-type: application/json\r\n";

    BOOL sent = WinHttpSendRequest(request.h, kHeaders, static_cast<DWORD>(wcslen(kHeaders)),
                                   const_cast<char*>(body.data()), static_cast<DWORD>(body.size()),
                                   static_cast<DWORD>(body.size()), 0);
    if (!sent || !WinHttpReceiveResponse(request.h, nullptr)) {
        outErr = "the request failed (no response from the network)";
        return false;
    }

    DWORD status = 0, statusSize = sizeof(status);
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_FLAG_NUMBER | WINHTTP_QUERY_STATUS_CODE,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);

    std::string response;
    for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request.h, &avail) || avail == 0) break;
        std::vector<char> buf(avail);
        DWORD read = 0;
        if (!WinHttpReadData(request.h, buf.data(), avail, &read)) break;
        response.append(buf.data(), read);
    }
    outResponse = response;
    if (status != 200) {
        std::string apiErr, ignore;
        ExtractResponseText(response, ignore, apiErr);
        outErr = "HTTP " + std::to_string(status) + (apiErr.empty() ? "" : ": " + apiErr);
        return false;
    }
    return true;
}
#endif

std::string BuildPrompt(const std::vector<std::string>& recentMessages,
                        const std::vector<std::pair<std::string, std::string>>& fileDiffs, size_t skippedFiles) {
    std::string prompt =
        "Write one short Perforce commit summary line (like a git commit subject: imperative "
        "mood, under 72 characters, no trailing period, no surrounding quotes) for the change "
        "below. Match the tone, phrasing and level of detail of the recent messages shown first "
        "(if any) - that's this project's house style. Reply with ONLY that single line - no "
        "explanation, no markdown, nothing else.\n\n";
    if (!recentMessages.empty()) {
        prompt += "Recent commit messages from this project, newest first (style reference only, "
                  "not part of this change):\n";
        for (auto& m : recentMessages) prompt += "- " + m + "\n";
        prompt += "\n";
    }
    for (auto& fd : fileDiffs) prompt += "--- " + fd.first + " ---\n" + fd.second + "\n\n";
    if (skippedFiles > 0) prompt += "(+" + std::to_string(skippedFiles) + " more file(s) not shown)\n";
    return prompt;
}

// Collapses a possibly multi-line changelist description to one clean line for the style
// reference: first non-empty line only, trimmed, capped so one huge old message can't blow out
// the prompt budget.
std::string FirstLineTrimmed(const std::string& s, size_t maxLen) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    size_t end = s.find('\n', start);
    std::string line = (end == std::string::npos) ? s.substr(start) : s.substr(start, end - start);
    size_t trimEnd = line.find_last_not_of(" \t\r");
    if (trimEnd != std::string::npos) line = line.substr(0, trimEnd + 1);
    if (line.size() > maxLen) line = line.substr(0, maxLen) + "...";
    return line;
}

// Turns the gathered old/new text pairs into compact per-file diff text and sends the HTTP
// request on a background thread. Always eventually sets job->done (success or failure).
void StartNetworkCall(std::shared_ptr<AiJob> job, const std::string& apiKey,
                      std::shared_ptr<std::vector<std::string>> recentMessages,
                      std::shared_ptr<std::vector<std::string>> names,
                      std::shared_ptr<std::vector<std::string>> oldTexts,
                      std::shared_ptr<std::vector<std::string>> newTexts, size_t skippedFiles) {
    std::vector<std::pair<std::string, std::string>> fileDiffs;
    const size_t kMaxFileChars = 2500;
    const size_t kMaxTotalChars = 12000;
    size_t total = 0;
    for (size_t i = 0; i < names->size(); ++i) {
        DiffResult res = DiffTexts((*oldTexts)[i], (*newTexts)[i]);
        std::string text;
        if (res.binary || res.tooLarge) {
            text = "(binary or too large to diff)";
        } else if (res.identical) {
            text = "(no textual change)";
        } else {
            for (auto& h : res.hunks) {
                for (auto& l : h.lines) {
                    if (l.kind == DiffLine::Kind::Same) continue;
                    text += (l.kind == DiffLine::Kind::Added ? "+" : "-");
                    text += l.text;
                    text += "\n";
                    if (text.size() > kMaxFileChars) break;
                }
                if (text.size() > kMaxFileChars) {
                    text += "...(truncated)\n";
                    break;
                }
            }
            if (text.empty()) text = "(no textual change)";
        }
        if (total + text.size() > kMaxTotalChars) {
            skippedFiles += names->size() - i;
            break;
        }
        total += text.size();
        fileDiffs.emplace_back((*names)[i], text);
    }
    std::string prompt = BuildPrompt(*recentMessages, fileDiffs, skippedFiles);

    std::thread([job, apiKey, prompt]() {
#ifdef _WIN32
        std::string body =
            "{\"contents\":[{\"parts\":[{\"text\":\"" + JsonEscape(prompt) +
            "\"}]}],\"generationConfig\":{\"maxOutputTokens\":100}}";
        std::wstring apiKeyW(apiKey.begin(), apiKey.end());  // Gemini keys are plain ASCII
        std::wstring path = L"/v1beta/models/gemini-3.5-flash-lite:generateContent?key=" + apiKeyW;
        std::string response, httpErr;
        bool okHttp = HttpsPost(L"generativelanguage.googleapis.com", path, body, response, httpErr);
        std::lock_guard<std::mutex> lk(job->m);
        if (!okHttp) {
            job->ok = false;
            job->resultOrError = httpErr.empty() ? "the network request failed" : httpErr;
        } else {
            std::string text, parseErr;
            if (ExtractResponseText(response, text, parseErr)) {
                job->ok = true;
                job->resultOrError = text;
            } else {
                job->ok = false;
                job->resultOrError = parseErr;
            }
        }
        job->done = true;
#else
        std::lock_guard<std::mutex> lk(job->m);
        job->ok = false;
        job->resultOrError = "AI commit summaries need the Windows build (they use WinHTTP).";
        job->done = true;
#endif
    }).detach();
}

}  // namespace

void RequestAiSummary(AppState& st) {
    if (st.aiBusy) return;
    if (st.anthropicApiKey.empty()) {
        ShowToast(st, "Add a (free) Gemini API key in Settings to use Generate.", true);
        st.showSettings = true;
        return;
    }
    std::vector<const UiFile*> staged;
    for (const auto& r : st.rows)
        if (r.group == UiFile::Group::Staged) staged.push_back(&r);
    if (staged.empty()) return;

    auto job = std::make_shared<AiJob>();
    st.aiBusy = true;
    const int reqId = ++st.aiRequestId;
    job->requestId = reqId;
    g_job = job;
    const std::string apiKey = st.anthropicApiKey;

    // Only ever reads: PrintHave (server) and the same readLocalFile the diff view already
    // uses. Never opens, edits, or touches anything - generating a message cannot change
    // what gets committed.
    const size_t kMaxFiles = 25;
    const size_t skippedFiles = staged.size() > kMaxFiles ? staged.size() - kMaxFiles : 0;
    const size_t n = std::min(staged.size(), kMaxFiles);

    auto names = std::make_shared<std::vector<std::string>>();
    auto oldTexts = std::make_shared<std::vector<std::string>>(n);
    auto newTexts = std::make_shared<std::vector<std::string>>(n);
    auto recentMessages = std::make_shared<std::vector<std::string>>();
    // +1: also waits on the recent-history fetch below, so the prompt can match house style.
    auto pending = std::make_shared<std::atomic<int>>(static_cast<int>(n) + 1);

    AppState* s = &st;
    auto finish = [s, job, apiKey, recentMessages, names, oldTexts, newTexts, skippedFiles, reqId]() {
        if (reqId != s->aiRequestId) return;  // a newer request superseded this one
        StartNetworkCall(job, apiKey, recentMessages, names, oldTexts, newTexts, skippedFiles);
    };

    // History is read-only context for matching tone/style - never required for the summary to
    // work, so a failed or empty fetch just means no style reference, not an error.
    s->backend->GetSubmittedChanges(
        8, [recentMessages, pending, finish](const Result& r, std::vector<Changelist> changes) {
            if (r.ok) {
                for (auto& c : changes) {
                    std::string line = FirstLineTrimmed(c.description, 100);
                    if (!line.empty()) recentMessages->push_back(line);
                }
            }
            if (pending->fetch_sub(1) == 1) finish();
        });

    for (size_t i = 0; i < n; ++i) {
        const UiFile* r = staged[i];
        names->push_back(r->name);
        if (r->e.action != FileAction::Delete && s->readLocalFile) s->readLocalFile(r->e.localPath, (*newTexts)[i]);
        if (r->e.action == FileAction::Add || r->e.action == FileAction::MoveAdd) {
            if (pending->fetch_sub(1) == 1) finish();
            continue;
        }
        const std::string path = r->e.depotPath.empty() ? r->e.localPath : r->e.depotPath;
        const size_t idx = i;
        s->backend->PrintHave(path, [oldTexts, idx, pending, finish](const Result&, std::string old) {
            if (idx < oldTexts->size()) (*oldTexts)[idx] = std::move(old);
            if (pending->fetch_sub(1) == 1) finish();
        });
    }
}

void CheckAiKey(AppState& st) {
    if (st.anthropicApiKey.empty()) {
        st.aiKey = AiKeyStatus::Unknown;
        return;
    }
    // A pasted key often carries a space or newline at the end: drop that.
    {
        const size_t b0 = st.anthropicApiKey.find_first_not_of(" \t\r\n");
        const size_t e0 = st.anthropicApiKey.find_last_not_of(" \t\r\n");
        st.anthropicApiKey = b0 == std::string::npos ? std::string() : st.anthropicApiKey.substr(b0, e0 - b0 + 1);
        if (st.anthropicApiKey.empty()) {
            st.aiKey = AiKeyStatus::Unknown;
            return;
        }
    }
    // Only characters that would break the request URL are refused here; Google decides the rest.
    for (unsigned char c : st.anthropicApiKey)
        if (c <= 0x20 || c >= 0x7F || c == '&' || c == '#' || c == '?' || c == '%' || c == '/' || c == '\\' || c == '"') {
            st.aiKey = AiKeyStatus::Invalid;
            st.aiKeyMessage = "contains a space or a character that can't be in a key";
            return;
        }
#ifdef _WIN32
    auto job = std::make_shared<AiJob>();
    g_keyJob = job;
    st.aiKey = AiKeyStatus::Checking;
    const std::string key = st.anthropicApiKey;
    std::thread([job, key]() {
        // Same endpoint + model as the Generate button (known to work), asking for a single token.
        const std::string body =
            "{\"contents\":[{\"parts\":[{\"text\":\"hi\"}]}],\"generationConfig\":{\"maxOutputTokens\":1}}";
        std::wstring path = L"/v1beta/models/gemini-3.5-flash-lite:generateContent?key=" + std::wstring(key.begin(), key.end());
        std::string response, err;
        const bool ok = HttpsPost(L"generativelanguage.googleapis.com", path, body, response, err);
        std::lock_guard<std::mutex> lk(job->m);
        job->ok = ok;
        job->resultOrError = err;
        job->done = true;
    }).detach();
#else
    st.aiKey = AiKeyStatus::Error;
    st.aiKeyMessage = "not supported on this platform";
#endif
}

static void TickAiKey(AppState& st) {
    if (!g_keyJob) return;
    std::shared_ptr<AiJob> job = g_keyJob;
    {
        std::lock_guard<std::mutex> lk(job->m);
        if (!job->done) return;
    }
    g_keyJob.reset();
    if (job->ok) {
        st.aiKey = AiKeyStatus::Valid;
        st.aiKeyMessage.clear();
    } else if (job->resultOrError.rfind("HTTP 429", 0) == 0) {
        st.aiKey = AiKeyStatus::Valid;  // rate limited = the key itself was accepted
        st.aiKeyMessage = "rate limited right now";
    } else if (job->resultOrError.rfind("HTTP 400", 0) == 0 || job->resultOrError.rfind("HTTP 401", 0) == 0 ||
               job->resultOrError.rfind("HTTP 403", 0) == 0) {
        st.aiKey = AiKeyStatus::Invalid;
        st.aiKeyMessage = FirstLine(job->resultOrError);
    } else {
        st.aiKey = AiKeyStatus::Error;
        st.aiKeyMessage = FirstLine(job->resultOrError);
    }
}

void TickAi(AppState& st) {
    TickAiKey(st);
    if (!g_job) return;
    bool done = false;
    {
        std::lock_guard<std::mutex> lk(g_job->m);
        done = g_job->done;
    }
    if (!done) return;
    std::shared_ptr<AiJob> job = g_job;
    g_job.reset();
    if (job->requestId != st.aiRequestId) return;  // superseded; st.aiBusy already reflects the newer one
    st.aiBusy = false;
    if (job->ok) {
        std::string msg = job->resultOrError;
        size_t b = msg.find_first_not_of(" \t\r\n\"");
        size_t e = msg.find_last_not_of(" \t\r\n\"");
        st.summary = (b == std::string::npos) ? std::string() : msg.substr(b, e - b + 1);
    } else {
        ShowToast(st, "Generate failed: " + FirstLine(job->resultOrError), true);
    }
}

}  // namespace ui
}  // namespace gitp4
