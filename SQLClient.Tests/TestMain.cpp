#include <cstdio>
#include <cstring>
#include <exception>

#include "SshTunnel.h"
#include "TestFramework.h"

std::vector<TestCase>& TestRegistry() {
    static std::vector<TestCase> tests;
    return tests;
}

// SQLClient.Tests [part]: with an argument, only the tests whose name contains it - for
// re-running one server test while chasing it (issue #49) without the whole suite.
int main(int argc, char** argv) {
    // The SSH tunnel tests (issue #94) have ssh.exe run this exe as its askpass helper.
    if (int code = 0; sqc::RunSshAskpassIfAsked(code)) return code;
    const char* only = argc > 1 ? argv[1] : nullptr;
    int failed = 0;
    size_t ran = 0;
    for (const TestCase& test : TestRegistry()) {
        if (only && !std::strstr(test.name, only)) continue;
        ++ran;
        try {
            test.run();
            std::printf("  pass  %s\n", test.name);
        } catch (const TestSkipped& s) {
            std::printf("  skip  %s (%s)\n", test.name, s.reason.c_str());
        } catch (const TestFailure& f) {
            ++failed;
            std::printf("  FAIL  %s\n        %s\n", test.name, f.message.c_str());
        } catch (const std::exception& e) {
            ++failed;
            std::printf("  FAIL  %s\n        threw: %s\n", test.name, e.what());
        }
        // Each line as it happens: a test that hangs is then the one after the last line.
        std::fflush(stdout);
    }
    std::printf("\n%zu tests, %d failed\n", ran, failed);
    return failed ? 1 : 0;
}
