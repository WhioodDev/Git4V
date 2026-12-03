// Line diff: normalisation, interning, Myers O(ND) (linear-space middle-snake variant)
// and unified-diff style hunk building.
#include "diff/Diff.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <unordered_map>

namespace gitp4 {
namespace {

constexpr size_t kBinaryProbe = 8 * 1024;

bool LooksBinary(const std::string& s) {
    size_t n = std::min(s.size(), kBinaryProbe);
    for (size_t i = 0; i < n; ++i)
        if (s[i] == '\0') return true;
    return false;
}

// Strips a UTF-8 BOM and converts CRLF / lone CR to LF.
std::string Normalise(const std::string& in) {
    size_t start = 0;
    if (in.size() >= 3 && (unsigned char)in[0] == 0xEF && (unsigned char)in[1] == 0xBB &&
        (unsigned char)in[2] == 0xBF)
        start = 3;
    std::string out;
    out.reserve(in.size() - start);
    for (size_t i = start; i < in.size(); ++i) {
        char c = in[i];
        if (c == '\r') {
            out.push_back('\n');
            if (i + 1 < in.size() && in[i + 1] == '\n') ++i;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

// Splits normalised text into lines (views into `text`). A trailing '\n' terminates the
// last line and does not create an extra empty line.
std::vector<std::string_view> SplitLines(const std::string& text) {
    std::vector<std::string_view> lines;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            lines.emplace_back(text.data() + pos, text.size() - pos);
            break;
        }
        lines.emplace_back(text.data() + pos, nl - pos);
        pos = nl + 1;
    }
    return lines;
}

inline bool IsWs(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

// Myers diff over interned line ids. Marks lines that are not part of the LCS.
class Myers {
public:
    Myers(const std::vector<int>& a, const std::vector<int>& b, std::vector<char>& chA,
          std::vector<char>& chB)
        : A(a), B(b), changedA(chA), changedB(chB) {
        size_t sz = a.size() + b.size() + 3;
        vf.resize(sz * 2 + 1);
        vb.resize(sz * 2 + 1);
    }

    void Compare(int a0, int a1, int b0, int b1) {
        while (true) {
            while (a0 < a1 && b0 < b1 && A[a0] == B[b0]) { ++a0; ++b0; }
            while (a0 < a1 && b0 < b1 && A[a1 - 1] == B[b1 - 1]) { --a1; --b1; }
            if (a0 == a1) {
                for (int j = b0; j < b1; ++j) changedB[j] = 1;
                return;
            }
            if (b0 == b1) {
                for (int i = a0; i < a1; ++i) changedA[i] = 1;
                return;
            }
            int x, y, u, v;
            MiddleSnake(a0, a1, b0, b1, x, y, u, v);
            // Recurse on the smaller half, loop on the other to bound stack depth.
            if ((x - a0) + (y - b0) < (a1 - u) + (b1 - v)) {
                Compare(a0, x, b0, y);
                a0 = u; b0 = v;
            } else {
                Compare(u, a1, v, b1);
                a1 = x; b1 = y;
            }
        }
    }

private:
    // Finds the middle snake of A[a0,a1) vs B[b0,b1) (both non-empty, no common
    // prefix/suffix). Outputs snake start (x,y) and end (u,v) in absolute indices.
    void MiddleSnake(int a0, int a1, int b0, int b1, int& sx, int& sy, int& ex, int& ey) {
        const int N = a1 - a0, M = b1 - b0;
        const int delta = N - M;
        const bool odd = (delta & 1) != 0;
        const int maxD = (N + M + 1) / 2;
        const int off = maxD + 1;
        // Give up on minimality past this many steps; any split point still yields a
        // correct (just not minimal) script.
        const int costLimit = std::max(1024, (int)(N + M) / 64);
        int* Vf = vf.data() + off;
        int* Vb = vb.data() + off;
        Vf[1] = 0;
        Vb[1] = 0;
        for (int d = 0; d <= maxD; ++d) {
            // Forward.
            for (int k = -d; k <= d; k += 2) {
                int x = (k == -d || (k != d && Vf[k - 1] < Vf[k + 1])) ? Vf[k + 1] : Vf[k - 1] + 1;
                int y = x - k;
                int x0 = x, y0 = y;
                while (x < N && y < M && A[a0 + x] == B[b0 + y]) { ++x; ++y; }
                Vf[k] = x;
                int kr = delta - k;
                if (odd && kr >= -(d - 1) && kr <= d - 1 && Vf[k] + Vb[kr] >= N) {
                    sx = a0 + x0; sy = b0 + y0; ex = a0 + x; ey = b0 + y;
                    return;
                }
            }
            // Backward (in reversed coordinates).
            for (int k = -d; k <= d; k += 2) {
                int x = (k == -d || (k != d && Vb[k - 1] < Vb[k + 1])) ? Vb[k + 1] : Vb[k - 1] + 1;
                int y = x - k;
                int x0 = x, y0 = y;
                while (x < N && y < M && A[a1 - 1 - x] == B[b1 - 1 - y]) { ++x; ++y; }
                Vb[k] = x;
                int kf = delta - k;
                if (!odd && kf >= -d && kf <= d && Vb[k] + Vf[kf] >= N) {
                    sx = a1 - x; sy = b1 - y; ex = a1 - x0; ey = b1 - y0;
                    return;
                }
            }
            if (d >= costLimit) {
                // Too expensive: split at the furthest-reaching forward point.
                int bestX = -1, bestY = -1;
                for (int k = -d; k <= d; k += 2) {
                    int x = std::min(Vf[k], N);
                    int y = x - k;
                    if (y < 0 || y > M) continue;
                    if (x + y >= N + M || x + y == 0) continue;
                    if (x + y > bestX + bestY) { bestX = x; bestY = y; }
                }
                if (bestX < 0) { bestX = N / 2; bestY = M / 2; if (bestX + bestY == 0) bestY = 1; }
                sx = ex = a0 + bestX;
                sy = ey = b0 + bestY;
                return;
            }
        }
        // Unreachable for valid input; fall back to a trivial split.
        sx = ex = a0 + N / 2;
        sy = ey = b0 + (M / 2 > 0 ? M / 2 : 1);
    }

    const std::vector<int>& A;
    const std::vector<int>& B;
    std::vector<char>& changedA;
    std::vector<char>& changedB;
    std::vector<int> vf, vb;
};

}  // namespace

DiffResult DiffTexts(const std::string& oldText, const std::string& newText,
                     const DiffOptions& opts) {
    DiffResult res;
    if (oldText.size() > opts.maxBytes || newText.size() > opts.maxBytes) {
        res.tooLarge = true;
        res.identical = (oldText == newText);
        return res;
    }
    if (LooksBinary(oldText) || LooksBinary(newText)) {
        res.binary = true;
        res.identical = (oldText == newText);
        return res;
    }

    const std::string oldN = Normalise(oldText);
    const std::string newN = Normalise(newText);
    if (oldN == newN) {
        res.identical = true;
        return res;
    }

    const std::vector<std::string_view> oldL = SplitLines(oldN);
    const std::vector<std::string_view> newL = SplitLines(newN);
    const int N = (int)oldL.size(), M = (int)newL.size();

    // Intern lines (optionally with whitespace stripped) to integer ids.
    std::vector<std::string> wsKeys;  // owns stripped keys when ignoring whitespace
    if (opts.ignoreWhitespace) {
        wsKeys.reserve((size_t)N + M);
        for (int pass = 0; pass < 2; ++pass)
            for (std::string_view l : (pass == 0 ? oldL : newL)) {
                std::string k;
                k.reserve(l.size());
                for (char c : l)
                    if (!IsWs(c)) k.push_back(c);
                wsKeys.push_back(std::move(k));
            }
    }
    auto key = [&](int side, int i) -> std::string_view {
        if (opts.ignoreWhitespace) return wsKeys[(size_t)(side == 0 ? i : N + i)];
        return side == 0 ? oldL[(size_t)i] : newL[(size_t)i];
    };

    std::unordered_map<std::string_view, int> ids;
    ids.reserve((size_t)(N + M) * 2 + 1);
    std::vector<int> a((size_t)N), b((size_t)M);
    std::vector<int> countA, countB;
    auto intern = [&](std::string_view s) {
        auto it = ids.emplace(s, (int)ids.size()).first;
        if ((size_t)it->second >= countA.size()) { countA.push_back(0); countB.push_back(0); }
        return it->second;
    };
    for (int i = 0; i < N; ++i) { a[(size_t)i] = intern(key(0, i)); ++countA[(size_t)a[(size_t)i]]; }
    for (int j = 0; j < M; ++j) { b[(size_t)j] = intern(key(1, j)); ++countB[(size_t)b[(size_t)j]]; }

    std::vector<char> changedA((size_t)N, 0), changedB((size_t)M, 0);

    // Strip common prefix/suffix.
    int pre = 0;
    while (pre < N && pre < M && a[(size_t)pre] == b[(size_t)pre]) ++pre;
    int suf = 0;
    while (suf < N - pre && suf < M - pre && a[(size_t)(N - 1 - suf)] == b[(size_t)(M - 1 - suf)]) ++suf;

    // Lines that occur only on one side can never match: mark them changed and run
    // Myers on the remaining lines only. This keeps the LCS (and thus minimality) intact
    // while making very different files cheap.
    std::vector<int> fa, fb, mapA, mapB;
    for (int i = pre; i < N - suf; ++i) {
        if (countB[(size_t)a[(size_t)i]] == 0) changedA[(size_t)i] = 1;
        else { fa.push_back(a[(size_t)i]); mapA.push_back(i); }
    }
    for (int j = pre; j < M - suf; ++j) {
        if (countA[(size_t)b[(size_t)j]] == 0) changedB[(size_t)j] = 1;
        else { fb.push_back(b[(size_t)j]); mapB.push_back(j); }
    }
    {
        std::vector<char> cfa(fa.size(), 0), cfb(fb.size(), 0);
        Myers my(fa, fb, cfa, cfb);
        my.Compare(0, (int)fa.size(), 0, (int)fb.size());
        for (size_t i = 0; i < cfa.size(); ++i) if (cfa[i]) changedA[(size_t)mapA[i]] = 1;
        for (size_t j = 0; j < cfb.size(); ++j) if (cfb[j]) changedB[(size_t)mapB[j]] = 1;
    }

    // Build the edit script: (kind, oldIdx, newIdx), removals before additions per group.
    struct Op { DiffLine::Kind kind; int i, j; };
    std::vector<Op> ops;
    ops.reserve((size_t)(N + M));
    {
        int i = 0, j = 0;
        while (i < N || j < M) {
            if (i < N && changedA[(size_t)i]) { ops.push_back({DiffLine::Kind::Removed, i++, -1}); ++res.removed; }
            else if (j < M && changedB[(size_t)j]) { ops.push_back({DiffLine::Kind::Added, -1, j++}); ++res.added; }
            else { ops.push_back({DiffLine::Kind::Same, i++, j++}); }
        }
    }
    if (res.added == 0 && res.removed == 0) return res;  // e.g. whitespace-only with ignoreWhitespace

    // Group changes into hunks.
    const int ctx = std::max(0, opts.context);
    const int nOps = (int)ops.size();
    // Number of old/new lines before each op index (prefix counts).
    int pos = 0;
    while (pos < nOps) {
        while (pos < nOps && ops[(size_t)pos].kind == DiffLine::Kind::Same) ++pos;
        if (pos >= nOps) break;
        int firstChange = pos;
        int lastChange = pos;
        int k = pos;
        while (k < nOps) {
            if (ops[(size_t)k].kind != DiffLine::Kind::Same) { lastChange = k; ++k; continue; }
            int run = k;
            while (run < nOps && ops[(size_t)run].kind == DiffLine::Kind::Same) ++run;
            if (run >= nOps || run - k > 2 * ctx) break;
            k = run;
        }
        int hBegin = std::max(0, firstChange - ctx);
        int hEnd = std::min(nOps, lastChange + 1 + ctx);

        DiffHunk h;
        // Lines preceding the hunk: derive from the first op's indices.
        int oldBefore = 0, newBefore = 0;
        {
            // Walk back to find counts: ops carry absolute indices, so find the first op
            // with a valid index on each side, else count from the hunk end.
            const Op& f = ops[(size_t)hBegin];
            if (f.i >= 0) oldBefore = f.i;
            else {
                int q = hBegin;
                while (q < nOps && ops[(size_t)q].i < 0) ++q;
                oldBefore = (q < nOps) ? ops[(size_t)q].i : N;
            }
            if (f.j >= 0) newBefore = f.j;
            else {
                int q = hBegin;
                while (q < nOps && ops[(size_t)q].j < 0) ++q;
                newBefore = (q < nOps) ? ops[(size_t)q].j : M;
            }
        }
        h.lines.reserve((size_t)(hEnd - hBegin));
        for (int q = hBegin; q < hEnd; ++q) {
            const Op& op = ops[(size_t)q];
            DiffLine dl;
            dl.kind = op.kind;
            if (op.i >= 0) { dl.oldLine = op.i + 1; ++h.oldCount; }
            if (op.j >= 0) { dl.newLine = op.j + 1; ++h.newCount; }
            // Same lines show the new text (they may differ in whitespace when ignored).
            std::string_view t = op.j >= 0 ? newL[(size_t)op.j] : oldL[(size_t)op.i];
            dl.text.assign(t.data(), t.size());
            h.lines.push_back(std::move(dl));
        }
        // Unified-diff convention: an empty side's start is the line *before* the hunk.
        h.oldStart = oldBefore + (h.oldCount > 0 ? 1 : 0);
        h.newStart = newBefore + (h.newCount > 0 ? 1 : 0);
        res.hunks.push_back(std::move(h));
        pos = hEnd;
    }
    return res;
}

bool ReadFileBytes(const std::string& path, std::string& out) {
    out.clear();
    // u8path: the path is UTF-8; a plain std::string would be read as the ANSI code page on Windows.
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    std::streamoff size = f.tellg();
    if (size < 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize((size_t)size);
    if (size > 0 && !f.read(&out[0], size)) { out.clear(); return false; }
    return true;
}

}  // namespace gitp4
