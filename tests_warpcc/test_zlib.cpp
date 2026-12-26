#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
    const char* zlibVersion();
    unsigned long compressBound(unsigned long sourceLen);
    int compress(unsigned char* dest, unsigned long* destLen, const unsigned char* source, unsigned long sourceLen);
    int uncompress(unsigned char* dest, unsigned long* destLen, const unsigned char* source, unsigned long sourceLen);
}

int main() {
    const char* msg = "Hello from warpcc C++23 linked directly against Apple system libz.1.dylib! "
                      "Hello from warpcc C++23 linked directly against Apple system libz.1.dylib!";
    unsigned long src_len = std::strlen(msg) + 1;
    unsigned long cmp_len = compressBound(src_len);
    std::vector<unsigned char> cmp(cmp_len);
    int r1 = compress(cmp.data(), &cmp_len, reinterpret_cast<const unsigned char*>(msg), src_len);
    if (r1 != 0) return 1;
    unsigned long out_len = src_len + 16;
    std::vector<unsigned char> out(out_len);
    int r2 = uncompress(out.data(), &out_len, cmp.data(), cmp_len);
    if (r2 != 0 || out_len != src_len || std::strcmp(reinterpret_cast<const char*>(out.data()), msg) != 0) return 2;
    std::printf("PASS_ZLIB version=%s %lu->%lu bytes\n", zlibVersion(), src_len, cmp_len);
    return 0;
}
