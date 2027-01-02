// The start of the JIT tests in WebAssembly. See build.sh.
#include "gtest/gtest.h"

extern "C" int run_tests(char *filter) {
    char name[] = "jit_tests";
    char *arguments[] = {name, filter, nullptr};
    int count = 2;
    testing::InitGoogleTest(&count, arguments);
    return RUN_ALL_TESTS();
}
