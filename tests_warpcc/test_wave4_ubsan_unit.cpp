// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
//
// Wave 4B Clang UBSan + ASan direct unit verification for:
// - src/os/dyn_import.h (ELF64 wrap, cyclic & DAG Mach-O tries <1ms, sizeofcmds wrap,
//   overlong ULEB128, FAT_MAGIC_64, exact .tbd -macos targets, GNU ld script parser
//   with /* comments */, quoted paths, AS_NEEDED, relative paths, and per-.so DT_SONAME)
// - plugins/warpdb/warpdb_schema.cpp (JsonParser INT64_MIN negation UB, overflow checks,
//   \uXXXX hex validation, trailing garbage, wsql foo$1 / $tag$ / nested comments / UNION)
// - libwarpcc WJIT OpenMP 5x load -> parallel -> unload (joinable worker teardown via atexit)

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "support/common.h"
#include "plugin/plugin.h"

// Minimal host definitions for standalone UBSan/ASan unit linkage against dyn_import.h & warpdb_schema.cpp.
namespace Ftl {
String read_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return String((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
bool is_c_cxx_keyword(StringView s) {
    return s == "int" || s == "class" || s == "struct" || s == "return" || s == "void";
}
}  // namespace Ftl

#include "os/dyn_import.h"
#include "warpdb/warpdb_schema.cpp"
#include "warpcc_jit.h"

namespace fs = std::filesystem;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const char* name, const std::string& detail = {}) {
    if (ok) {
        ++g_pass;
        std::printf("  [PASS] %s\n", name);
    } else {
        ++g_fail;
        std::fprintf(stderr, "  [FAIL] %s%s%s\n", name, detail.empty() ? "" : ": ", detail.c_str());
    }
}

void put_u16_le(std::string& b, size_t off, uint16_t v) {
    b[off] = char(v & 0xffu);
    b[off + 1] = char((v >> 8) & 0xffu);
}
void put_u32_le(std::string& b, size_t off, uint32_t v) {
    for (int k = 0; k < 4; ++k) b[off + k] = char((v >> (8 * k)) & 0xffu);
}
void put_u64_le(std::string& b, size_t off, uint64_t v) {
    for (int k = 0; k < 8; ++k) b[off + k] = char((v >> (8 * k)) & 0xffu);
}
void put_u32_be(std::string& b, size_t off, uint32_t v) {
    for (int k = 0; k < 4; ++k) b[off + k] = char((v >> (24 - 8 * k)) & 0xffu);
}
void put_u64_be(std::string& b, size_t off, uint64_t v) {
    for (int k = 0; k < 8; ++k) b[off + k] = char((v >> (56 - 8 * k)) & 0xffu);
}

// Build a minimal valid 64-bit little-endian ELF shared object with DT_SONAME and one exported FUNC symbol.
std::string make_synthetic_elf64_so(const std::string& soname, const std::string& sym, bool a64 = true) {
    // Layout:
    // [0..64)     ELF64 header
    // [64..128)   .dynstr (NUL + soname + NUL + sym + NUL)
    // [128..176)  .dynamic (DT_SONAME + DT_NULL)
    // [176..224)  .dynsym (STN_UNDEF + 1 global FUNC entry)
    // [224..480)  4 section headers (NULL, .dynstr, .dynamic, .dynsym)
    std::string b(480, '\0');
    b[0] = 0x7f; b[1] = 'E'; b[2] = 'L'; b[3] = 'F';
    b[4] = 2; b[5] = 1; b[6] = 1;
    put_u16_le(b, 16, 3);                      // ET_DYN
    put_u16_le(b, 18, a64 ? 183u : 62u);       // EM_AARCH64 / EM_X86_64
    put_u64_le(b, 40, 224);                    // e_shoff
    put_u16_le(b, 58, 64);                     // e_shentsize
    put_u16_le(b, 60, 4);                      // e_shnum

    // .dynstr at 64
    size_t so_off = 1;
    std::memcpy(&b[64 + so_off], soname.data(), soname.size());
    size_t sym_off = so_off + soname.size() + 1;
    std::memcpy(&b[64 + sym_off], sym.data(), sym.size());

    // .dynamic at 128: DT_SONAME (14) -> so_off, DT_NULL (0)
    put_u64_le(b, 128, 14);
    put_u64_le(b, 136, so_off);
    put_u64_le(b, 144, 0);
    put_u64_le(b, 152, 0);

    // .dynsym at 176: entry 0 = undef, entry 1 = STB_GLOBAL(1)<<4 | STT_FUNC(2), shndx=1
    put_u32_le(b, 176 + 24, uint32_t(sym_off));
    b[176 + 24 + 4] = char((1u << 4) | 2u);
    put_u16_le(b, 176 + 24 + 6, 1);

    // sh[1]: SHT_STRTAB (3) at 64, size 64
    put_u32_le(b, 224 + 64 + 4, 3);
    put_u64_le(b, 224 + 64 + 24, 64);
    put_u64_le(b, 224 + 64 + 32, 64);

    // sh[2]: SHT_DYNAMIC (6) at 128, size 48, link=1
    put_u32_le(b, 224 + 128 + 4, 6);
    put_u64_le(b, 224 + 128 + 24, 128);
    put_u64_le(b, 224 + 128 + 32, 48);
    put_u32_le(b, 224 + 128 + 40, 1);

    // sh[3]: SHT_DYNSYM (11) at 176, size 48, link=1, entsize=24
    put_u32_le(b, 224 + 192 + 4, 11);
    put_u64_le(b, 224 + 192 + 24, 176);
    put_u64_le(b, 224 + 192 + 32, 48);
    put_u32_le(b, 224 + 192 + 40, 1);
    put_u64_le(b, 224 + 192 + 56, 24);
    return b;
}

void write_file_str(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(s.data(), static_cast<std::streamsize>(s.size()));
}

}  // namespace

int main(int argc, char** argv) {
    const char* warpcc_bin = argc > 1 ? argv[1] : "./build/warpcc";
    std::printf("=== Wave 4B Direct UBSan/ASan Unit Suite ===\n");

    // --- 1. dyn_import.h: ELF64 64-bit wrap-around checks ---
    {
        std::string elf(128, '\0');
        elf[0] = 0x7f; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
        elf[4] = 2; elf[5] = 1; elf[6] = 1;
        put_u16_le(elf, 18, 183);
        put_u64_le(elf, 40, 0xffffffffffffffc0ULL);
        put_u16_le(elf, 58, 64);
        put_u16_le(elf, 60, 2);
        Ftl::DynImport::DynLib dl;
        check(!Ftl::DynImport::detail::parse_elf64_so(elf, true, dl), "ubsan_elf64_shoff_wrap");

        // Also test wrapping SHT_GNU_HASH section offset/size
        std::string elf2 = make_synthetic_elf64_so("libx.so.1", "fn_x", true);
        // Overwrite sh[0] (unused) with SHT_GNU_HASH having wrap-around off/sz
        put_u32_le(elf2, 224 + 4, 0x6ffffff6u);
        put_u64_le(elf2, 224 + 24, 0xffffffffffffff00ULL);
        put_u64_le(elf2, 224 + 32, 0x200ULL);
        Ftl::DynImport::DynLib dl2;
        check(!Ftl::DynImport::detail::parse_elf64_so(elf2, true, dl2), "ubsan_elf64_gnuhash_wrap");
    }

    // --- 2. dyn_import.h: 64-byte cyclic Mach-O export trie (<1 ms) + DAG trie + overlong ULEB128 ---
    {
        std::string mo(64, '\0');
        put_u32_le(mo, 0, 0xfeedfacfu);
        put_u32_le(mo, 4, 0x0100000cu);
        put_u32_le(mo, 12, 6);
        put_u32_le(mo, 16, 1);
        put_u32_le(mo, 20, 16);
        put_u32_le(mo, 32, 0x80000033u);
        put_u32_le(mo, 36, 16);
        put_u32_le(mo, 40, 48);
        put_u32_le(mo, 44, 16);
        mo[48] = 0; mo[49] = 2;
        mo[50] = 'a'; mo[51] = 0; mo[52] = 0;
        mo[53] = 'b'; mo[54] = 0; mo[55] = 0;
        Ftl::DynImport::DynLib dl;
        auto t0 = std::chrono::steady_clock::now();
        bool ok = Ftl::DynImport::detail::parse_macho(mo, true, dl);
        auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
        check(!ok && us < 1000, "ubsan_64b_cyclic_macho_trie_under_1ms", "us=" + std::to_string(us));

        // 2^64-path acyclic DAG trie (16 chained 2-child diamond nodes): visited set caps to <= 16 visits (<1ms)
        std::string dag;
        for (int n = 0; n < 20; ++n) {
            size_t next_off = (n + 1) * 8;
            dag.push_back(0); // term_size
            if (n == 19) {
                dag.push_back(0); // leaf
                dag.resize(dag.size() + 6, 0);
            } else {
                dag.push_back(2); // 2 children pointing to next_off
                dag.push_back('a'); dag.push_back(0); dag.push_back(char(next_off));
                dag.push_back('b'); dag.push_back(0); dag.push_back(char(next_off));
            }
        }
        Ftl::DynImport::detail::TrieWalkState st;
        Vec<String> out_syms;
        String prefix;
        auto td0 = std::chrono::steady_clock::now();
        Ftl::DynImport::detail::walk_macho_trie(
            reinterpret_cast<const u8*>(dag.data()), dag.size(), 0, prefix, out_syms, st, 0);
        auto dus = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - td0).count();
        check(st.visits <= 20 && dus < 1000, "ubsan_dag_macho_trie_under_1ms",
              "visits=" + std::to_string(st.visits) + " us=" + std::to_string(dus));

        // Overlong ULEB128 shift UB check
        u8 bad_uleb[12];
        std::memset(bad_uleb, 0x80, sizeof(bad_uleb));
        bad_uleb[11] = 0x01;
        size_t pos = 0;
        u64 val = 0;
        check(!Ftl::DynImport::detail::read_uleb(bad_uleb, sizeof(bad_uleb), pos, val), "ubsan_overlong_uleb128_rejected");

        // 48-byte sizeofcmds wrap
        std::string mo48(48, '\0');
        put_u32_le(mo48, 0, 0xfeedfacfu);
        put_u32_le(mo48, 4, 0x0100000cu);
        put_u32_le(mo48, 16, 1);
        put_u32_le(mo48, 20, 0xffffffe8u);
        Ftl::DynImport::DynLib dl48;
        check(!Ftl::DynImport::detail::parse_macho(mo48, true, dl48), "ubsan_macho_48b_sizeofcmds_wrap");
    }

    // --- 3. dyn_import.h: FAT_MAGIC_64 overflow rejection + .tbd exact target matching ---
    {
        std::string fat64_bad(48, '\0');
        put_u32_be(fat64_bad, 0, 0xcafebabfu);
        put_u32_be(fat64_bad, 4, 1);
        put_u32_be(fat64_bad, 8, 0x0100000cu);
        put_u64_be(fat64_bad, 16, 0xffffffffffffffe0ULL);
        put_u64_be(fat64_bad, 24, 0x40ULL);
        Ftl::DynImport::DynLib dlf;
        check(!Ftl::DynImport::detail::parse_macho(fat64_bad, true, dlf), "ubsan_fat64_offset_wrap_rejected");

        std::string tbd = R"(--- !tapi-tbd
tbd-version: 4
targets: [ arm64-ios, arm64-macos, x86_64-ios-simulator, x86_64-macos ]
install-name: '/usr/lib/libdemo.dylib'
exports:
  - targets: [ arm64-ios, arm64-maccatalyst ]
    symbols: [ _only_ios ]
  - targets: [ arm64-macos ]
    symbols: [ _only_arm64_mac ]
  - targets: [ x86_64-ios-simulator ]
    symbols: [ _only_x64_sim ]
  - targets: [ x86_64-macos ]
    symbols: [ _only_x64_mac ]
...
)";
        Ftl::DynImport::DynLib dl_a64, dl_x64;
        bool ok_a64 = Ftl::DynImport::detail::parse_tbd(tbd, true, dl_a64);
        bool ok_x64 = Ftl::DynImport::detail::parse_tbd(tbd, false, dl_x64);
        check(ok_a64 && dl_a64.symbols.size() == 1 && dl_a64.symbols[0] == "only_arm64_mac",
              "ubsan_tbd_exact_arm64_macos_match");
        check(ok_x64 && dl_x64.symbols.size() == 1 && dl_x64.symbols[0] == "only_x64_mac",
              "ubsan_tbd_exact_x86_64_macos_match");
    }

    // --- 4. dyn_import.h: GNU ld script parser (/* comments */, quotes, AS_NEEDED, relative paths, distinct DT_SONAMEs) ---
    {
        fs::path tmp = fs::temp_directory_path() / "warpcc_wave4b_ubsan_ld_tmp";
        std::error_code ec;
        fs::remove_all(tmp, ec);
        fs::create_directories(tmp);
        write_file_str(tmp / "libalpha.so", make_synthetic_elf64_so("libalpha.so.1", "alpha_fn", true));
        write_file_str(tmp / "libbeta.so", make_synthetic_elf64_so("libbeta.so.2", "beta_fn", true));
        write_file_str(tmp / "libcommented.so", make_synthetic_elf64_so("libcommented.so.9", "commented_fn", true));
        std::string script =
            "/* GNU ld script\n"
            "   Ignore commented path: " + (tmp / "libcommented.so").string() + "\n"
            "*/\n"
            "OUTPUT_FORMAT(elf64-littleaarch64)\n"
            "GROUP ( \"" + (tmp / "libalpha.so").string() + "\" , AS_NEEDED ( libbeta.so ) )\n";
        fs::path ld_path = tmp / "libcombo.so";
        write_file_str(ld_path, script);

        Vec<Ftl::DynImport::DynLib> libs;
        bool ok = Ftl::DynImport::load_dyn_libs(ld_path.string(), libs, true);
        check(ok && libs.size() == 2
                  && libs[0].install_name == "libalpha.so.1" && libs[0].symbols.size() == 1 && libs[0].symbols[0] == "alpha_fn"
                  && libs[1].install_name == "libbeta.so.2" && libs[1].symbols.size() == 1 && libs[1].symbols[0] == "beta_fn",
              "ubsan_gnu_ld_script_comments_quotes_asneeded_sonames");
        fs::remove_all(tmp, ec);
    }

    // --- 5. warpdb_schema.cpp: direct UBSan check on INT64_MIN, overflow, \uXXXX, trailing garbage, wsql ---
    {
        const Ftl::Plugin::Plugin* plug = Ftl::Plugin::registry_count > 0 ? Ftl::Plugin::registry[0] : nullptr;
        check(plug != nullptr && plug->provide != nullptr && plug->literal != nullptr, "ubsan_warpdb_schema_registered");

        auto run_schema = [&](const char* json) {
            Ftl::Plugin::Out out;
            Ftl::Plugin::FileIn fin{"table.meta.json", json, false, true, &out};
            plug->provide(fin, out);
            return out;
        };
        auto out_min = run_schema(R"({"name":"t","format_version":-2147483648,"num_rows":-9223372036854775808,"note":"\u0041","columns":[{"name":"c","type":"int64"}]})");
        std::string emitted;
        for (const auto& p : out_min.pieces) emitted += p.text;
        check(!out_min.failed() && emitted.find("(-9223372036854775807LL - 1LL)") != std::string::npos
                  && emitted.find("(-2147483647 - 1)") != std::string::npos,
              "ubsan_json_int64_min_and_int32_min_clean");
        check(run_schema(R"({"name":"t","num_rows":9223372036854775808,"columns":[]})").failed(),
              "ubsan_json_int64_max_plus_1_rejected");
        check(run_schema(R"({"name":"t","num_rows":-9223372036854775809,"columns":[]})").failed(),
              "ubsan_json_int64_min_minus_1_rejected");
        check(run_schema(R"({"name":"t","format_version":2147483648,"columns":[]})").failed(),
              "ubsan_json_fmt_version_overflow_rejected");
        check(run_schema(R"({"name":"t","note":"\u\"\"\"\"","columns":[]})").failed(),
              "ubsan_json_bad_u_escape_rejected");
        check(run_schema(R"({"name":"t","columns":[]} garbage)").failed(),
              "ubsan_json_trailing_garbage_rejected");

        auto run_wsql = [&](const char* sql) {
            Ftl::Plugin::Out out;
            Ftl::Plugin::LiteralIn lin{"wsql", sql, sql, 1, {}};
            plug->literal(lin, out);
            return out;
        };
        auto w1 = run_wsql("SELECT foo$1, $tag$bar $99$tag$, /* /* $88 */ */ $1 FROM t");
        check(!w1.failed() && !w1.pieces.empty() && w1.pieces[0].text.find("<1UL>") != std::string::npos,
              "ubsan_wsql_ident_dollar_tag_nested_comment");
        auto w2 = run_wsql("(SELECT $1) UNION (SELECT $2)");
        check(!w2.failed() && !w2.pieces.empty() && w2.pieces[0].text.find("<2UL>") != std::string::npos,
              "ubsan_wsql_paren_union");
        check(run_wsql("SELECT $tag$unterminated").failed(), "ubsan_wsql_unterm_tag_rejected");
    }

    // --- 6. libwarpcc WJIT OpenMP 5x load/call/unload (verifying atexit(__warp_omp_shutdown) joins workers!) ---
    {
        WarpccJitOpts opt = WARPCC_JIT_OPTS_INIT;
        opt.warpcc_bin = warpcc_bin;
        opt.max_workers = 1;
        opt.enable_plugins = 0;
        const char* flags[] = {"-fopenmp"};
        opt.extra_flags = flags;
        opt.n_extra_flags = 1;
        char* err = nullptr;
        WarpccJitCtx* ctx = warpcc_jit_create(&opt, &err);
        check(ctx != nullptr, "ubsan_wjit_omp_ctx_create", err ? err : "");
        if (ctx) {
            const char* src = R"(
#include <omp.h>
extern "C" long long wjit_omp_sum(int n) {
    long long s = 0;
    #pragma omp parallel for num_threads(4) reduction(+:s)
    for (int i = 1; i <= n; ++i) s += i;
    return s;
}
)";
            uint8_t* blob = nullptr;
            size_t blob_len = 0;
            int rc = warpcc_jit_compile_blob(ctx, src, std::strlen(src), &blob, &blob_len, &err);
            check(rc == 0, "ubsan_wjit_omp_compile", err ? err : "");
            if (rc == 0) {
                bool all_ok = true;
                for (int i = 0; i < 5; ++i) {
                    WarpccJitMod* mod = warpcc_jit_load_blob(ctx, blob, blob_len, nullptr, 0, &err);
                    if (!mod) { all_ok = false; break; }
                    using Fn = long long(*)(int);
                    Fn fn = reinterpret_cast<Fn>(warpcc_jit_sym(mod, "wjit_omp_sum"));
                    if (!fn || fn(1000) != 500500LL) { all_ok = false; warpcc_jit_unload(mod); break; }
                    warpcc_jit_unload(mod);
                }
                check(all_ok, "ubsan_wjit_omp_5x_load_call_unload_worker_join");
                warpcc_jit_free(blob);
            }
            warpcc_jit_destroy(ctx);
        }
        if (err) warpcc_jit_free(err);
    }

    std::printf("=== Wave 4B UBSan Unit Results: %d passed, %d failed ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
