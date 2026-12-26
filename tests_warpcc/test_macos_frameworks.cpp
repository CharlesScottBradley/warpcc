// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// macOS test for -liconv (.tbd reexported-libraries) and -framework CoreFoundation.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
// From libiconv.tbd (which reexports libcharset.1.tbd)
const char* locale_charset(void);
void* iconv_open(const char* tocode, const char* fromcode);
int iconv_close(void* cd);
size_t iconv(void* cd, char** inbuf, size_t* inbytesleft, char** outbuf, size_t* outbytesleft);

// From CoreFoundation.framework (.tbd)
typedef const void* CFTypeRef;
typedef const void* CFStringRef;
typedef const void* CFAllocatorRef;
CFStringRef CFStringCreateWithCString(CFAllocatorRef alloc, const char* cStr, uint32_t encoding);
long CFStringGetLength(CFStringRef theString);
void CFRelease(CFTypeRef cf);
}

int main() {
    // 1. Symbol from reexported libcharset.1.tbd via -liconv!
    const char* cs = locale_charset();
    if (!cs || !*cs) {
        std::printf("FAIL: locale_charset() returned null/empty\n");
        return 1;
    }
    // 2. Direct symbol from libiconv.tbd
    void* cd = iconv_open("UTF-8", "ASCII");
    if (cd == reinterpret_cast<void*>(-1)) {
        std::printf("FAIL: iconv_open failed\n");
        return 2;
    }
    char src[] = "warpcc-iconv";
    char dst[64] = {};
    char* in_p = src;
    char* out_p = dst;
    size_t in_left = std::strlen(src);
    size_t out_left = sizeof(dst) - 1;
    if (iconv(cd, &in_p, &in_left, &out_p, &out_left) == static_cast<size_t>(-1)) {
        std::printf("FAIL: iconv failed\n");
        return 3;
    }
    iconv_close(cd);
    if (std::strcmp(dst, "warpcc-iconv") != 0) {
        std::printf("FAIL: iconv mismatch '%s'\n", dst);
        return 4;
    }

    // 3. -framework CoreFoundation
    constexpr uint32_t kCFStringEncodingUTF8 = 0x08000100u;
    CFStringRef s = CFStringCreateWithCString(nullptr, "hello warpcc framework", kCFStringEncodingUTF8);
    if (!s) {
        std::printf("FAIL: CFStringCreateWithCString returned null\n");
        return 5;
    }
    long len = CFStringGetLength(s);
    CFRelease(s);
    if (len != 22) {
        std::printf("FAIL: CFStringGetLength=%ld (want 22)\n", len);
        return 6;
    }

    std::printf("MACOS_FRAMEWORKS PASS (charset=%s iconv=%s cf_len=%ld)\n", cs, dst, len);
    return 0;
}
