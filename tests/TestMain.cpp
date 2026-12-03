#include "Test.h"

int main(int argc, char** argv) {
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    for (auto& c : testfw::Registry()) {
        if (filter && std::string(c.name).find(filter) == std::string::npos) continue;
        int before = testfw::Failures();
        c.fn();
        ++run;
        std::printf("%s %s\n", testfw::Failures() == before ? "ok  " : "FAIL", c.name);
    }
    std::printf("%d tests, %d failures\n", run, testfw::Failures());
    return testfw::Failures() ? 1 : 0;
}
