#include "Test.h"
#include "diff/Diff.h"

#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

using namespace gitp4;

namespace {

std::vector<std::string> Lines(const std::string& s) {
    std::vector<std::string> out;
    size_t p = 0;
    while (p < s.size()) {
        size_t nl = s.find('\n', p);
        if (nl == std::string::npos) { out.push_back(s.substr(p)); break; }
        out.push_back(s.substr(p, nl - p));
        p = nl + 1;
    }
    return out;
}

std::string Join(const std::vector<std::string>& v) {
    std::string s;
    for (auto& l : v) { s += l; s += '\n'; }
    return s;
}

std::string Header(const DiffHunk& h) {
    char buf[128];
    std::snprintf(buf, sizeof buf, "@@ -%d,%d +%d,%d @@", h.oldStart, h.oldCount, h.newStart, h.newCount);
    return buf;
}

// Unified-diff body (without file headers), in the same format `diff -u` prints when every
// header shows explicit counts.
std::string Render(const DiffResult& r) {
    std::string s;
    for (auto& h : r.hunks) {
        s += Header(h) + "\n";
        for (auto& l : h.lines) {
            s += l.kind == DiffLine::Kind::Same ? ' ' : l.kind == DiffLine::Kind::Added ? '+' : '-';
            s += l.text + "\n";
        }
    }
    return s;
}

// Applies the hunks to old lines; also verifies line numbers / counts are consistent.
bool Apply(const std::vector<std::string>& oldL, const DiffResult& r, std::vector<std::string>& out,
           std::vector<std::string>& oldBack) {
    out.clear();
    oldBack.clear();
    int oi = 0;  // next old line (0-based) not yet copied
    int prevOldEnd = 0;
    for (auto& h : r.hunks) {
        int start0 = h.oldCount > 0 ? h.oldStart - 1 : h.oldStart;  // 0-based first old line
        if (start0 < prevOldEnd || start0 > (int)oldL.size()) return false;
        while (oi < start0) { out.push_back(oldL[oi]); oldBack.push_back(oldL[oi]); ++oi; }
        int newStart0 = h.newCount > 0 ? h.newStart - 1 : h.newStart;
        if (newStart0 != (int)out.size()) return false;
        int oc = 0, nc = 0;
        for (auto& l : h.lines) {
            if (l.kind != DiffLine::Kind::Added) {
                if (oi >= (int)oldL.size() || oldL[oi] != l.text || l.oldLine != oi + 1) return false;
                oldBack.push_back(oldL[oi]);
                ++oi; ++oc;
            } else if (l.oldLine != 0) return false;
            if (l.kind != DiffLine::Kind::Removed) {
                if (l.newLine != (int)out.size() + 1) return false;
                out.push_back(l.text);
                ++nc;
            } else if (l.newLine != 0) return false;
        }
        if (oc != h.oldCount || nc != h.newCount) return false;
        prevOldEnd = oi;
    }
    while (oi < (int)oldL.size()) { out.push_back(oldL[oi]); oldBack.push_back(oldL[oi]); ++oi; }
    return true;
}

int LcsLen(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    std::vector<int> prev(b.size() + 1, 0), cur(b.size() + 1, 0);
    for (size_t i = 1; i <= a.size(); ++i) {
        for (size_t j = 1; j <= b.size(); ++j)
            cur[j] = a[i - 1] == b[j - 1] ? prev[j - 1] + 1 : std::max(prev[j], cur[j - 1]);
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

std::string Numbered(int n, int from = 1) {
    std::string s;
    for (int i = from; i < from + n; ++i) s += "line " + std::to_string(i) + "\n";
    return s;
}

}  // namespace

TEST(Diff_bothEmpty) {
    DiffResult r = DiffTexts("", "");
    CHECK(r.identical);
    CHECK(r.hunks.empty());
}

TEST(Diff_emptyVsText) {
    DiffResult r = DiffTexts("", "a\nb\n");
    CHECK(!r.identical);
    CHECK_EQ(r.added, 2);
    CHECK_EQ(r.removed, 0);
    CHECK_EQ(r.hunks.size(), (size_t)1);
    // diff -u prints "@@ -0,0 +1,2 @@"
    CHECK_EQ(Render(r), std::string("@@ -0,0 +1,2 @@\n+a\n+b\n"));
}

TEST(Diff_textVsEmpty) {
    DiffResult r = DiffTexts("a\nb\nc\n", "");
    CHECK_EQ(r.added, 0);
    CHECK_EQ(r.removed, 3);
    CHECK_EQ(Render(r), std::string("@@ -1,3 +0,0 @@\n-a\n-b\n-c\n"));
    CHECK_EQ(r.hunks[0].lines[2].oldLine, 3);
    CHECK_EQ(r.hunks[0].lines[2].newLine, 0);
}

TEST(Diff_identical) {
    std::string t = Numbered(100);
    DiffResult r = DiffTexts(t, t);
    CHECK(r.identical);
    CHECK(!r.binary);
    CHECK(r.hunks.empty());
    CHECK_EQ(r.added + r.removed, 0);
}

TEST(Diff_crlfVsLfIdentical) {
    CHECK(DiffTexts("a\r\nb\r\nc\r\n", "a\nb\nc\n").identical);
    CHECK(DiffTexts("a\rb\rc\r", "a\nb\nc\n").identical);   // old Mac CR
    CHECK(DiffTexts("a\r\nb\rc\n", "a\nb\nc\n").identical);  // mixed
}

TEST(Diff_bomStripped) {
    CHECK(DiffTexts("\xEF\xBB\xBFhello\r\nworld\r\n", "hello\nworld\n").identical);
    DiffResult r = DiffTexts("\xEF\xBB\xBF" "x\n", "y\n");
    CHECK_EQ(Render(r), std::string("@@ -1,1 +1,1 @@\n-x\n+y\n"));
}

TEST(Diff_trailingNewlineNoPhantomLine) {
    DiffResult r = DiffTexts("a\nb\n", "a\nb\nc\n");
    CHECK_EQ(r.added, 1);
    CHECK_EQ(r.removed, 0);
    CHECK_EQ(Render(r), std::string("@@ -1,2 +1,3 @@\n a\n b\n+c\n"));
    // Missing final newline is not a line difference.
    DiffResult r2 = DiffTexts("a\nb", "a\nb\n");
    CHECK(r2.hunks.empty());
    CHECK_EQ(r2.added + r2.removed, 0);
    // A genuine empty last line is a line.
    DiffResult r3 = DiffTexts("a\n", "a\n\n");
    CHECK_EQ(r3.added, 1);
    CHECK_EQ(Render(r3), std::string("@@ -1,1 +1,2 @@\n a\n+\n"));
}

TEST(Diff_singleChangeInMiddle) {
    std::string o = Numbered(20);
    std::string n = o;
    n.replace(n.find("line 10\n"), 8, "LINE TEN\n");
    DiffResult r = DiffTexts(o, n);
    CHECK_EQ(r.added, 1);
    CHECK_EQ(r.removed, 1);
    CHECK_EQ(r.hunks.size(), (size_t)1);
    // diff -u: @@ -7,7 +7,7 @@
    CHECK_EQ(Render(r), std::string("@@ -7,7 +7,7 @@\n line 7\n line 8\n line 9\n-line 10\n+LINE TEN\n"
                                    " line 11\n line 12\n line 13\n"));
    const DiffHunk& h = r.hunks[0];
    CHECK_EQ(h.lines[3].kind == DiffLine::Kind::Removed, true);
    CHECK_EQ(h.lines[3].oldLine, 10);
    CHECK_EQ(h.lines[4].newLine, 10);
    CHECK_EQ(h.lines[5].oldLine, 11);
    CHECK_EQ(h.lines[5].newLine, 11);
}

TEST(Diff_hunkMerging) {
    // Changes at lines 5 and 11: gap of 5 unchanged lines (6..10) <= 2*3 -> one hunk.
    auto L = Lines(Numbered(30));
    auto N1 = L;
    N1[4] = "X5";
    N1[10] = "X11";
    DiffResult r = DiffTexts(Join(L), Join(N1));
    CHECK_EQ(r.hunks.size(), (size_t)1);
    CHECK_EQ(Header(r.hunks[0]), std::string("@@ -2,13 +2,13 @@"));  // diff -u
    // Gap of exactly 6 (changes at 5 and 12) still merges.
    auto N2 = L;
    N2[4] = "X5";
    N2[11] = "X12";
    r = DiffTexts(Join(L), Join(N2));
    CHECK_EQ(r.hunks.size(), (size_t)1);
    CHECK_EQ(Header(r.hunks[0]), std::string("@@ -2,14 +2,14 @@"));
    // Gap of 7 (changes at 5 and 13) splits.
    auto N3 = L;
    N3[4] = "X5";
    N3[12] = "X13";
    r = DiffTexts(Join(L), Join(N3));
    CHECK_EQ(r.hunks.size(), (size_t)2);
    CHECK_EQ(Header(r.hunks[0]), std::string("@@ -2,7 +2,7 @@"));
    CHECK_EQ(Header(r.hunks[1]), std::string("@@ -10,7 +10,7 @@"));
}

TEST(Diff_hunkNumbersMatchDiffU) {
    // Expected output captured from GNU `diff -u old new` (file headers stripped;
    // GNU omits ",1" counts, which we print explicitly here).
    std::string o = Numbered(40);
    auto L = Lines(o);
    std::vector<std::string> n;
    // delete lines 1-2, insert after 15, replace 25..26 by 3 lines, delete 40, append 2.
    for (int i = 0; i < 40; ++i) {
        int ln = i + 1;
        if (ln <= 2) continue;
        if (ln == 25) { n.push_back("a"); n.push_back("b"); n.push_back("c"); continue; }
        if (ln == 26) continue;
        if (ln == 40) continue;
        n.push_back(L[i]);
        if (ln == 15) n.push_back("inserted");
    }
    n.push_back("tail1");
    n.push_back("tail2");
    DiffResult r = DiffTexts(o, Join(n));
    std::vector<std::string> hdrs;
    for (auto& h : r.hunks) hdrs.push_back(Header(h));
    // diff -u output headers:
    //   @@ -1,5 +1,3 @@
    //   @@ -13,6 +11,7 @@
    //   @@ -22,8 +21,9 @@
    //   @@ -37,4 +37,5 @@
    CHECK_EQ(hdrs.size(), (size_t)4);
    if (hdrs.size() == 4) {
        CHECK_EQ(hdrs[0], std::string("@@ -1,5 +1,3 @@"));
        CHECK_EQ(hdrs[1], std::string("@@ -13,6 +11,7 @@"));
        CHECK_EQ(hdrs[2], std::string("@@ -22,8 +21,9 @@"));
        CHECK_EQ(hdrs[3], std::string("@@ -37,4 +37,5 @@"));
    }
    CHECK_EQ(r.added, 6);
    CHECK_EQ(r.removed, 5);
}

TEST(Diff_pureInsertionAndDeletionStarts) {
    // Insert 1 line after line 10 with context 0: diff -U0 prints "@@ -10,0 +11,1 @@"
    DiffOptions o0;
    o0.context = 0;
    auto L = Lines(Numbered(20));
    auto N = L;
    N.insert(N.begin() + 10, "new");
    DiffResult r = DiffTexts(Join(L), Join(N), o0);
    CHECK_EQ(r.hunks.size(), (size_t)1);
    CHECK_EQ(Header(r.hunks[0]), std::string("@@ -10,0 +11,1 @@"));
    // Delete line 11 with context 0: "@@ -11,1 +10,0 @@"
    auto D = L;
    D.erase(D.begin() + 10);
    r = DiffTexts(Join(L), Join(D), o0);
    CHECK_EQ(Header(r.hunks[0]), std::string("@@ -11,1 +10,0 @@"));
    // Insert at very start with context 0: "@@ -0,0 +1,1 @@"
    auto S = L;
    S.insert(S.begin(), "first");
    r = DiffTexts(Join(L), Join(S), o0);
    CHECK_EQ(Header(r.hunks[0]), std::string("@@ -0,0 +1,1 @@"));
}

TEST(Diff_binary) {
    std::string bin("abc\0def\n", 8);
    DiffResult r = DiffTexts(bin, "abc\n");
    CHECK(r.binary);
    CHECK(r.hunks.empty());
    r = DiffTexts("abc\n", bin);
    CHECK(r.binary);
    // NUL beyond the first 8 KB is not detected as binary.
    std::string late(9000, 'x');
    late += '\0';
    r = DiffTexts(late, "x\n");
    CHECK(!r.binary);
}

TEST(Diff_tooLarge) {
    DiffOptions o;
    o.maxBytes = 100;
    std::string big(101, 'a');
    DiffResult r = DiffTexts(big, "a\n", o);
    CHECK(r.tooLarge);
    CHECK(r.hunks.empty());
    CHECK_EQ(r.added + r.removed, 0);
    r = DiffTexts("a\n", big, o);
    CHECK(r.tooLarge);
    std::string ok(100, 'a');
    r = DiffTexts(ok, "a\n", o);
    CHECK(!r.tooLarge);
}

TEST(Diff_ignoreWhitespace) {
    std::string o = "int main() {\n  return 0;\n}\n";
    std::string n = "int main()  {\n\treturn  0;\n}\n";
    DiffResult r = DiffTexts(o, n);
    CHECK_EQ(r.added, 2);
    CHECK_EQ(r.removed, 2);
    DiffOptions iw;
    iw.ignoreWhitespace = true;
    r = DiffTexts(o, n, iw);
    CHECK(r.hunks.empty());
    CHECK_EQ(r.added + r.removed, 0);
    // A real change is still found.
    r = DiffTexts(o, "int main()  {\n\treturn 1;\n}\n", iw);
    CHECK_EQ(r.added, 1);
    CHECK_EQ(r.removed, 1);
    CHECK_EQ(Header(r.hunks[0]), std::string("@@ -1,3 +1,3 @@"));
}

TEST(Diff_contextZeroAndLarge) {
    auto L = Lines(Numbered(10));
    auto N = L;
    N[4] = "five";
    DiffOptions o;
    o.context = 0;
    DiffResult r = DiffTexts(Join(L), Join(N), o);
    CHECK_EQ(Render(r), std::string("@@ -5,1 +5,1 @@\n-line 5\n+five\n"));
    o.context = 100;
    r = DiffTexts(Join(L), Join(N), o);
    CHECK_EQ(r.hunks.size(), (size_t)1);
    CHECK_EQ(Header(r.hunks[0]), std::string("@@ -1,10 +1,10 @@"));
}

TEST(Diff_randomApplyBack) {
    std::mt19937 rng(12345);
    int bad = 0, nonMinimal = 0;
    for (int iter = 0; iter < 200; ++iter) {
        int alpha = 2 + (int)(rng() % 6);  // small alphabet -> many repeats
        int n = (int)(rng() % 60), m = (int)(rng() % 60);
        std::vector<std::string> a, b;
        for (int i = 0; i < n; ++i) a.push_back(std::string(1, (char)('a' + rng() % alpha)));
        if (iter % 2) {  // derived edit of a
            for (auto& s : a) {
                int r = (int)(rng() % 10);
                if (r == 0) continue;
                if (r == 1) b.push_back("z");
                b.push_back(s);
            }
        } else {
            for (int j = 0; j < m; ++j) b.push_back(std::string(1, (char)('a' + rng() % alpha)));
        }
        DiffOptions opt;
        opt.context = (int)(rng() % 5);
        DiffResult r = DiffTexts(Join(a), Join(b), opt);
        if (a == b) { CHECK(r.identical); continue; }
        std::vector<std::string> out, oldBack;
        if (!Apply(a, r, out, oldBack) || out != b || oldBack != a) { ++bad; continue; }
        int lcs = LcsLen(a, b);
        if (r.added != (int)b.size() - lcs || r.removed != (int)a.size() - lcs) ++nonMinimal;
        int add = 0, rem = 0;
        for (auto& h : r.hunks)
            for (auto& l : h.lines) {
                add += l.kind == DiffLine::Kind::Added;
                rem += l.kind == DiffLine::Kind::Removed;
            }
        if (add != r.added || rem != r.removed) ++bad;
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(nonMinimal, 0);
}

TEST(Diff_randomLargerApplyBack) {
    // Bigger inputs exercise the middle-snake recursion more deeply.
    std::mt19937 rng(777);
    int bad = 0;
    for (int iter = 0; iter < 20; ++iter) {
        std::vector<std::string> a, b;
        int n = 500 + (int)(rng() % 1500);
        for (int i = 0; i < n; ++i) a.push_back("l" + std::to_string(rng() % 50));
        for (auto& s : a) {
            int r = (int)(rng() % 8);
            if (r == 0) continue;
            if (r == 1) b.push_back("l" + std::to_string(rng() % 60));
            b.push_back(s);
        }
        DiffResult r = DiffTexts(Join(a), Join(b));
        std::vector<std::string> out, oldBack;
        if (!Apply(a, r, out, oldBack) || out != b || oldBack != a) ++bad;
    }
    CHECK_EQ(bad, 0);
}

TEST(Diff_perf50k) {
    // Timing test: flaky under sanitizers / loaded CI machines, so only run on request.
    const char* perf = std::getenv("GITP4_PERF_TESTS");
    if (!perf || !*perf || std::string(perf) == "0") {
        std::printf("  skipped (set GITP4_PERF_TESTS=1 to run)\n");
        return;
    }
    std::string o;
    o.reserve(50000 * 40);
    for (int i = 0; i < 50000; ++i) o += "    value_" + std::to_string(i) + " = compute(" + std::to_string(i % 97) + ");\r\n";
    auto L = Lines(o);
    std::vector<std::string> n;
    for (int i = 0; i < 50000; ++i) {
        std::string s = L[i].substr(0, L[i].size() - 1);  // drop '\r'
        if (i == 100 || i == 25000 || i == 49990) s += " // changed";
        if (i == 30000) continue;
        n.push_back(s);
        if (i == 40000) n.push_back("inserted");
    }
    std::string ns = Join(n);
    auto t0 = std::chrono::steady_clock::now();
    DiffResult r = DiffTexts(o, ns);
    auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  50k lines, few changes: %.2f ms\n", ms);
    CHECK_EQ(r.added, 4);
    CHECK_EQ(r.removed, 4);
    CHECK_EQ(r.hunks.size(), (size_t)5);
    CHECK(ms < 100.0);

    // Completely different 50k files should also stay fast (unique-line discarding).
    std::string o2, n2;
    for (int i = 0; i < 50000; ++i) { o2 += "old " + std::to_string(i) + "\n"; n2 += "new " + std::to_string(i) + "\n"; }
    t0 = std::chrono::steady_clock::now();
    r = DiffTexts(o2, n2);
    ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  50k lines, all different: %.2f ms\n", ms);
    CHECK_EQ(r.added, 50000);
    CHECK_EQ(r.removed, 50000);
    CHECK(ms < 500.0);

    // Many scattered changes among highly repetitive lines (worst-ish case for Myers).
    std::mt19937 rng(1);
    std::string o3, n3;
    for (int i = 0; i < 50000; ++i) {
        std::string s = "x" + std::to_string(rng() % 8) + "\n";
        o3 += s;
        if (rng() % 10 == 0) n3 += "x" + std::to_string(rng() % 8) + "\n";
        else n3 += s;
    }
    t0 = std::chrono::steady_clock::now();
    r = DiffTexts(o3, n3);
    ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  50k repetitive lines, ~10%% changed: %.2f ms\n", ms);
    std::vector<std::string> out, oldBack;
    CHECK(Apply(Lines(o3), r, out, oldBack));
    CHECK(out == Lines(n3));
    CHECK(ms < 2000.0);
}

TEST(Diff_readFileBytes) {
    const char* path = "test_diff_tmp.bin";
    std::string data("a\r\nb\0c", 6);
    FILE* f = std::fopen(path, "wb");
    CHECK(f != nullptr);
    if (f) { std::fwrite(data.data(), 1, data.size(), f); std::fclose(f); }
    std::string got;
    CHECK(ReadFileBytes(path, got));
    CHECK(got == data);
    std::remove(path);
    CHECK(!ReadFileBytes("definitely/does/not/exist.txt", got));
}
