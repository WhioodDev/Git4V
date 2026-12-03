// Tiny test framework. In any tests/*.cpp:
//   TEST(Diff_simple) { CHECK(1 + 1 == 2); CHECK_EQ(a, b); }
#pragma once
#include <cstdio>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace testfw {
struct Case { const char* name; std::function<void()> fn; };
inline std::vector<Case>& Registry() { static std::vector<Case> r; return r; }
inline int& Failures() { static int f = 0; return f; }
struct Reg { Reg(const char* n, std::function<void()> f) { Registry().push_back({n, std::move(f)}); } };
}  // namespace testfw

#define TEST(name) static void name(); static testfw::Reg reg_##name(#name, name); static void name()
#define CHECK(cond) do { if (!(cond)) { std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++testfw::Failures(); } } while (0)
#define CHECK_EQ(a, b) do { auto _a = (a); auto _b = (b); if (!(_a == _b)) { std::ostringstream _s; _s << _a << " != " << _b; \
    std::printf("  FAIL %s:%d: %s == %s (%s)\n", __FILE__, __LINE__, #a, #b, _s.str().c_str()); ++testfw::Failures(); } } while (0)
