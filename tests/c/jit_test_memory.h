// Memory with machine code, for tests of the JIT.
#pragma once
extern "C" {
#include "../../Engine/jit/jit_backend.h"
}
#include <vector>

struct Memory {
    size_t size = 0; // first, since setting code sets it
    void *code;
    explicit Memory(const std::vector<uint8_t> &bytes)
        : code(allocate(bytes, &size)) {}
    static void *allocate(const std::vector<uint8_t> &bytes, size_t *size) {
        JIT_BYTES all{};
        all.bytes = const_cast<uint8_t *>(bytes.data());
        all.size = bytes.size();
        return jit_code_alloc(nullptr, &all, size);
    }
    ~Memory() { jit_code_free(code, size); }
};
