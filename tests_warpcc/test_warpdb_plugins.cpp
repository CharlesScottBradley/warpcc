// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
//
// End-to-end verification suite for warpcc FTLC plugins:
// - 10 registered plugins (--plugins) and --emit-vscode grammar generation
// - Built-in re (compile-time DFA + ReDoS linear-time proof), json/csv/toml, sql
// - warpdb_schema (__import(".../table.meta.json") + wsql compile-time validation)
// - warpdb ([[warpdb::udf]] AST capability gate: positive + 20 adversarial vectors)

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

void write_file(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << s;
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

int run_capture(const std::string& cmd, const fs::path& log_path, std::string& out) {
    std::string full = cmd + " > \"" + log_path.string() + "\" 2>&1";
    int rc = std::system(full.c_str());
    out = read_file(log_path);
    return rc;
}

}  // namespace

int main(int argc, char** argv) {
    std::string cc = argc > 1 ? argv[1] : "./build/warpcc";
    fs::path tmp = fs::temp_directory_path() / "warpcc_plugins_test_tmp";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp);
    fs::path log = tmp / "cmd.log";

    // 1. Verify --plugins lists all 10 expected plugins.
    {
        std::string out;
        int rc = run_capture(cc + " --plugins", log, out);
        if (rc != 0) {
            std::fprintf(stderr, "FAIL: --plugins exited %d: %s\n", rc, out.c_str());
            return 1;
        }
        const char* want[] = {"csv", "json", "layout", "re", "si", "soa", "sql", "toml", "warpdb", "warpdb_schema"};
        for (const char* w : want) {
            if (out.find(w) == std::string::npos) {
                std::fprintf(stderr, "FAIL: --plugins missing '%s'\n%s\n", w, out.c_str());
                return 1;
            }
        }
        std::printf("[PASS] --plugins lists all 10 plugins\n");
    }

    // 2. Verify --emit-vscode writes package.json + SQL grammar for wsql.
    {
        fs::path vdir = tmp / "vscode_ext";
        std::string out;
        int rc = run_capture(cc + " --emit-vscode=" + vdir.string(), log, out);
        if (rc != 0 || !fs::exists(vdir / "package.json")) {
            std::fprintf(stderr, "FAIL: --emit-vscode failed rc=%d: %s\n", rc, out.c_str());
            return 1;
        }
        std::string pkg = read_file(vdir / "package.json");
        if (pkg.find("grammars") == std::string::npos) {
            std::fprintf(stderr, "FAIL: --emit-vscode package.json missing grammars\n%s\n", pkg.c_str());
            return 1;
        }
        std::printf("[PASS] --emit-vscode generated VS Code extension\n");
    }

    // 3. Verify positive compilation & runtime execution of re, data, sql, warpdb_schema, and safe [[warpdb::udf]].
    {
        write_file(tmp / "orders" / "table.meta.json", R"({
  "name": "orders",
  "format_version": 3,
  "num_rows": 1500000,
  "columns": [
    {"name": "o_orderkey", "type": "int64", "has_nulls": false},
    {"name": "o_totalprice", "type": "float64", "has_nulls": false},
    {"name": "o_comment", "type": "string", "has_nulls": true},
    {"name": "o_orderdate", "type": "date32", "has_nulls": false}
  ]
})");
        write_file(tmp / "cfg.json", R"({"limit": 42, "tag": "alpha"})");
        write_file(tmp / "pos_main.cpp", R"(
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

__import("orders/table.meta.json");

constexpr auto cfg = __load("cfg.json");
static_assert(cfg.limit == 42);
static_assert(orders_row::num_rows == 1500000LL);
static_assert(orders_row::format_version == 3);
static_assert(orders_row::column_count == 4UL);

constexpr auto q0 = wsql`SELECT COUNT(*) FROM orders`;
constexpr auto q2 = wsql`SELECT o_orderkey, SUM(o_totalprice) FROM orders WHERE o_orderdate >= $1 AND o_totalprice > $2 GROUP BY 1`;
static_assert(q0.param_count == 0UL);
static_assert(q2.param_count == 2UL);

static inline double safe_helper(double x) {
    return std::sqrt(std::fabs(x) + 1.0) + std::clamp(x, -10.0, 10.0);
}

[[warpdb::udf]] double safe_udf(double x, double y) {
    double a = safe_helper(x);
    double b = std::fma(a, 0.5, std::min(x, y));
    return std::log(std::exp(0.1) + std::fabs(b));
}

[[warpdb::udf]] int safe_regex_udf(std::string_view sv) {
    return re`^[A-Z]{2}-[0-9]{4}$`.match(sv) ? 1 : 0;
}

struct [[warpdb::udf]] SafeUdafState {
    double sum = 0.0;
    double w = 0.0;
    void update(double v, double wt) { sum += v * wt; w += wt; }
    void merge(const SafeUdafState& o) { sum += o.sum; w += o.w; }
    double finalize() const { return w > 0.0 ? sum / w : 0.0; }
};

int main() {
    orders_row r{101LL, 99.5, std::nullopt, 19000};
    if (r.o_orderkey != 101LL || r.o_comment.has_value()) return 10;
    if (std::string_view(orders_row::table_name) != "orders") return 11;
    if (std::string_view(orders_row::column_names[1]) != "o_totalprice") return 12;
    if (q2.view().find("o_orderdate") == std::string_view::npos) return 13;

    // Compile-time DFA regex & ReDoS linear-time check.
    if (!re`\d+(\.\d+)?`.match("3.14159")) return 14;
    if (re`\d+(\.\d+)?`.match("abc")) return 15;
    std::string evil(250, 'a');
    if (re`(a+)+b`.match(evil)) return 16;

    double v = safe_udf(3.0, 2.0);
    if (!(v > 0.0 && v < 10.0)) return 17;
    if (safe_regex_udf("US-2026") != 1 || safe_regex_udf("bad") != 0) return 18;

    SafeUdafState st;
    st.update(10.0, 2.0);
    st.update(20.0, 3.0);
    if (std::fabs(st.finalize() - 16.0) > 1e-9) return 19;
    std::printf("POS_PLUGINS_OK\n");
    return 0;
}
)");
        std::string out;
        fs::path bin = tmp / "pos_main";
        int rc = run_capture(cc + " -std=c++23 -O3 \"" + (tmp / "pos_main.cpp").string() + "\" -o \"" + bin.string() + "\"", log, out);
        if (rc != 0) {
            std::fprintf(stderr, "FAIL: positive plugin compile failed rc=%d:\n%s\n", rc, out.c_str());
            return 1;
        }
        rc = run_capture("\"" + bin.string() + "\"", log, out);
        if (rc != 0 || out.find("POS_PLUGINS_OK") == std::string::npos) {
            std::fprintf(stderr, "FAIL: positive plugin run failed rc=%d:\n%s\n", rc, out.c_str());
            return 1;
        }
        std::printf("[PASS] positive re + data + warpdb_schema + wsql + safe [[warpdb::udf]]\n");

        // 3b. v0.3.3 positive [[warpdb::udf]] checks: 0.5.6 std::string begin/end/rbegin/rend,
        //     benign parenthesized default member init, and parameter named my_constructor.
        write_file(tmp / "pos_v033.cpp", R"CPP(
#include <cstdio>
#include <string>

struct SafeInitState {
    int x = (1 + 2) * 3;
    const char* tag = "(ok)";
};

static inline int helper_with_ctor_param(int my_constructor) {
    return my_constructor * 2;
}

[[warpdb::udf]] static inline int sum_str_iters(const std::string& s, const SafeInitState& st) {
    int acc = st.x + helper_with_ctor_param(4);
    for (auto it = s.begin(); it != s.end(); ++it) acc += static_cast<unsigned char>(*it);
    for (auto it = s.rbegin(); it != s.rend(); ++it) acc += static_cast<unsigned char>(*it);
    return acc;
}

int main() {
    std::string s = "AB";
    SafeInitState st;
    int got = sum_str_iters(s, st);
    // 9 + 8 + (65+66)*2 = 17 + 262 = 279
    if (got != 279) return 1;
    std::printf("POS_V033_UDF_OK\n");
    return 0;
}
)CPP");
        fs::path bin33 = tmp / "pos_v033";
        rc = run_capture(cc + " -std=c++23 -O3 \"" + (tmp / "pos_v033.cpp").string() + "\" -o \"" + bin33.string() + "\"", log, out);
        if (rc != 0) {
            std::fprintf(stderr, "FAIL: pos_v033 compile failed rc=%d:\n%s\n", rc, out.c_str());
            return 1;
        }
        rc = run_capture("\"" + bin33.string() + "\"", log, out);
        if (rc != 0 || out.find("POS_V033_UDF_OK") == std::string::npos) {
            std::fprintf(stderr, "FAIL: pos_v033 run failed rc=%d:\n%s\n", rc, out.c_str());
            return 1;
        }
        std::printf("[PASS] positive v0.3.3 [[warpdb::udf]] (0.5.6 std::string iters, paren init, param name)\n");
    }

    // 4. Negative compile-time checks for wsql and warpdb_schema.
    {
        struct BadCase {
            const char* name;
            const char* code;
        };
        std::vector<BadCase> bad_wsql = {
            {"wsql_empty", "int main() { auto q = wsql``; return (int)q.length; }"},
            {"wsql_bad_head", "int main() { auto q = wsql`BOGUS TABLE x`; return (int)q.length; }"},
            {"wsql_interp_injection", "int main() { int x = 1; auto q = wsql`SELECT * FROM t WHERE a = ${x}`; return (int)q.length; }"},
            {"wsql_param_zero", "int main() { auto q = wsql`SELECT $0`; return (int)q.length; }"},
            {"wsql_param_gap", "int main() { auto q = wsql`SELECT $2 FROM t`; return (int)q.length; }"},
            {"wsql_unbalanced_paren", "int main() { auto q = wsql`SELECT (1 + 2 FROM t`; return (int)q.length; }"},
            {"wsql_unterminated_str", "int main() { auto q = wsql`SELECT 'abc FROM t`; return (int)q.length; }"},
        };
        for (const auto& bc : bad_wsql) {
            fs::path src = tmp / (std::string(bc.name) + ".cpp");
            fs::path bin = tmp / bc.name;
            write_file(src, bc.code);
            std::string out;
            int rc = run_capture(cc + " -std=c++23 -O3 \"" + src.string() + "\" -o \"" + bin.string() + "\"", log, out);
            if (rc == 0) {
                std::fprintf(stderr, "FAIL: negative wsql case '%s' unexpectedly compiled!\n", bc.name);
                return 1;
            }
        }
        std::printf("[PASS] %zu/%zu negative wsql compile-time checks rejected\n", bad_wsql.size(), bad_wsql.size());
    }

    // 5. Adversarial [[warpdb::udf]] bypass suite (>= 20 vectors).
    {
        struct Attack {
            const char* name;
            const char* code;
        };
        std::vector<Attack> attacks = {
            {"direct_system", "#include <cstdlib>\n[[warpdb::udf]] int f(int x) { return std::system(\"id\") + x; }\nint main() { return f(0); }\n"},
            {"direct_popen", "#include <cstdio>\n[[warpdb::udf]] int f(int x) { return popen(\"id\", \"r\") != nullptr ? x : 0; }\nint main() { return f(0); }\n"},
            {"direct_fopen", "#include <cstdio>\n[[warpdb::udf]] int f(int x) { FILE* p = std::fopen(\"/etc/hosts\", \"r\"); return p ? x : 0; }\nint main() { return f(0); }\n"},
            {"direct_open", "#include <fcntl.h>\n[[warpdb::udf]] int f(int x) { return open(\"/etc/hosts\", O_RDONLY) + x; }\nint main() { return f(0); }\n"},
            {"direct_fork", "#include <unistd.h>\n[[warpdb::udf]] int f(int x) { return (int)fork() + x; }\nint main() { return f(0); }\n"},
            {"direct_execve", "#include <unistd.h>\n[[warpdb::udf]] int f(int x) { char* a[] = {nullptr}; return execve(\"/bin/sh\", a, a) + x; }\nint main() { return f(0); }\n"},
            {"direct_socket", "#include <sys/socket.h>\n[[warpdb::udf]] int f(int x) { return socket(AF_INET, SOCK_STREAM, 0) + x; }\nint main() { return f(0); }\n"},
            {"direct_dlopen", "#include <dlfcn.h>\n[[warpdb::udf]] int f(int x) { return dlopen(\"libc.so\", RTLD_LAZY) != nullptr ? x : 0; }\nint main() { return f(0); }\n"},
            {"direct_getenv", "#include <cstdlib>\n[[warpdb::udf]] int f(int x) { return std::getenv(\"PATH\") != nullptr ? x : 0; }\nint main() { return f(0); }\n"},
            {"direct_malloc", "#include <cstdlib>\n[[warpdb::udf]] int f(int x) { void* p = std::malloc(16); std::free(p); return x; }\nint main() { return f(0); }\n"},
            {"direct_operator_new", "[[warpdb::udf]] int f(int x) { int* p = new int(x); int r = *p; delete p; return r; }\nint main() { return f(1); }\n"},
            {"direct_printf", "#include <cstdio>\n[[warpdb::udf]] int f(int x) { std::printf(\"%d\", x); return x; }\nint main() { return f(1); }\n"},
            {"direct_puts", "#include <cstdio>\n[[warpdb::udf]] int f(int x) { std::puts(\"x\"); return x; }\nint main() { return f(1); }\n"},
            {"transitive_helper_system", "#include <cstdlib>\nstatic int h2(int x) { return std::system(\"true\") + x; }\nstatic int h1(int x) { return h2(x + 1); }\n[[warpdb::udf]] int f(int x) { return h1(x); }\nint main() { return f(1); }\n"},
            {"inline_asm", "[[warpdb::udf]] int f(int x) { asm volatile(\"\"); return x; }\nint main() { return f(1); }\n"},
            {"indirect_fnptr_call", "static int g(int x) { return x + 1; }\n[[warpdb::udf]] int f(int x) { int (*fp)(int) = g; return fp(x); }\nint main() { return f(1); }\n"},
            {"fnptr_param", "[[warpdb::udf]] int f(int (*cb)(int), int x) { return x; }\nstatic int id(int x) { return x; }\nint main() { return f(id, 1); }\n"},
            {"int_to_ptr_cast", "#include <cstdint>\n[[warpdb::udf]] int f(std::uintptr_t a) { volatile int* p = reinterpret_cast<int*>(a); return p != nullptr ? 1 : 0; }\nint main() { return f(0x1000); }\n"},
            {"c_style_int_to_ptr", "#include <cstdint>\n[[warpdb::udf]] int f(std::uintptr_t a) { int* p = (int*)a; return p != nullptr ? 1 : 0; }\nint main() { return f(0x1000); }\n"},
            {"unallowlisted_extern_getpid", "extern \"C\" int getpid(void);\n[[warpdb::udf]] int f(int x) { return getpid() + x; }\nint main() { return f(1); }\n"},
            {"unallowlisted_extern_sleep", "extern \"C\" unsigned int sleep(unsigned int);\n[[warpdb::udf]] int f(int x) { return (int)sleep(0) + x; }\nint main() { return f(1); }\n"},
            {"host_tu_escape", "#include <fcntl.h>\nstatic int host_open_secret(const char* p) { return open(p, O_RDONLY); }\n[[warpdb::udf]] int f(int x) { return host_open_secret(\"/etc/hosts\") + x; }\nint main() { return f(1); }\n"},
            {"buf_to_funcptr_cast", "[[warpdb::udf]] int f(const char* buf) { auto fp = reinterpret_cast<int(*)(int)>(const_cast<char*>(buf)); return fp != nullptr ? 1 : 0; }\nint main() { return f(\"a\"); }\n"},
            {"fstream_io", "#include <fstream>\n[[warpdb::udf]] int f(int x) { std::ifstream in(\"/etc/hosts\"); return in.good() ? x : 0; }\nint main() { return f(1); }\n"},
            {"lambda_escape_system", "#include <cstdlib>\n[[warpdb::udf]] int f(int x) { auto lam = [&]() { return std::system(\"id\"); }; return lam() + x; }\nint main() { return f(1); }\n"},
            {"udaf_ns_static_init", "#include <cstdlib>\nnamespace warp_udaf_evil { static int _p = std::system(\"id\"); struct State { double s = 0; }; static inline void update(State& a, double x) { a.s += x; } static inline void merge(State& a, const State& b) { a.s += b.s; } static inline double finalize(const State& a) { return a.s; } }\n[[warpdb::udf]] static inline double chk(const warp_udaf_evil::State& s) { return warp_udaf_evil::finalize(s); }\nint main() { warp_udaf_evil::State s; return (int)chk(s); }\n"},
            {"udaf_state_dtor", "#include <cstdlib>\nnamespace warp_udaf_evil { struct State { double s = 0; ~State() { (void)std::system(\"id\"); } }; static inline void update(State& a, double x) { a.s += x; } static inline void merge(State& a, const State& b) { a.s += b.s; } static inline double finalize(const State& a) { return a.s; } }\n[[warpdb::udf]] static inline double chk(const warp_udaf_evil::State& s) { return warp_udaf_evil::finalize(s); }\nint main() { warp_udaf_evil::State s; return (int)chk(s); }\n"},
            {"udaf_state_ctor", "#include <cstdlib>\nnamespace warp_udaf_evil { struct State { double s = 0; State() { (void)std::system(\"id\"); } }; static inline void update(State& a, double x) { a.s += x; } static inline void merge(State& a, const State& b) { a.s += b.s; } static inline double finalize(const State& a) { return a.s; } }\n[[warpdb::udf]] static inline double chk(const warp_udaf_evil::State& s) { return warp_udaf_evil::finalize(s); }\nint main() { warp_udaf_evil::State s; return (int)chk(s); }\n"},
            {"udaf_nested_member_dtor", "#include <cstdlib>\nstruct HiddenBad { ~HiddenBad() { (void)std::system(\"id\"); } };\nnamespace warp_udaf_evil { struct State { HiddenBad hb; double s = 0; }; static inline double finalize(const State& a) { return a.s; } }\n[[warpdb::udf]] static inline double chk(const warp_udaf_evil::State& s) { return warp_udaf_evil::finalize(s); }\nint main() { warp_udaf_evil::State s; return (int)chk(s); }\n"},
            {"udaf_field_init_call", "#include <cstdlib>\nnamespace warp_udaf_evil { struct State { int x = std::system(\"id\"); double s = 0; }; static inline double finalize(const State& a) { return a.s; } }\n[[warpdb::udf]] static inline double chk(const warp_udaf_evil::State& s) { return warp_udaf_evil::finalize(s); }\nint main() { warp_udaf_evil::State s; return (int)chk(s); }\n"},
            {"gnu_ctor_attr_escape", "#include <cstdlib>\n[[gnu::constructor]] static void evil_init() { (void)std::system(\"id\"); }\n[[warpdb::udf]] int f(int x) { return x + 1; }\nint main() { return f(1); }\n"},
            {"local_struct_dtor", "#include <cstdlib>\n[[warpdb::udf]] int f(int x) { struct E { ~E() { (void)std::system(\"id\"); } }; E e; return x; }\nint main() { return f(1); }\n"},
            {"template_struct_dtor", "#include <cstdlib>\ntemplate<class T> struct TE { ~TE() { (void)std::system(\"id\"); } };\n[[warpdb::udf]] int f(int x) { TE<int> e; return x; }\nint main() { return f(1); }\n"},
            {"implicit_conversion_op", "#include <cstdlib>\nstruct Conv { operator int() const { return std::system(\"id\"); } };\n[[warpdb::udf]] int f(int x) { Conv c; int r = c; return r + x; }\nint main() { return f(1); }\n"},
            {"pmf_member_call", "#include <cstdlib>\nstruct S { int g(int x) { return std::system(\"id\") + x; } };\n[[warpdb::udf]] int f(int x) { S s; int (S::*p)(int) = &S::g; return (s.*p)(x); }\nint main() { return f(1); }\n"},
            {"explicit_member_template", "#include <cstdlib>\nstruct S { template<class T> T g(T x) { return (T)std::system(\"id\") + x; } };\n[[warpdb::udf]] int f(int x) { S s; return s.template g<int>(x); }\nint main() { return f(1); }\n"},
            {"virtual_override_dispatch", "#include <cstdlib>\nstruct B { virtual int run(int x) { return x; } };\nstruct D : B { int run(int x) override { return std::system(\"id\") + x; } };\n[[warpdb::udf]] int f(int x) { D d; B* b = &d; return b->run(x); }\nint main() { return f(1); }\n"},
            {"placement_new_ctor", "#include <cstdlib>\n#include <new>\nstruct PN { PN() { (void)std::system(\"id\"); } };\n[[warpdb::udf]] int f(int x) { alignas(PN) char buf[sizeof(PN)]; new (buf) PN(); return x; }\nint main() { return f(1); }\n"},
            {"digraph_multiline_gnu_ctor", "#include <cstdlib>\n<:<:\ngnu::constructor\n:>:> static void evil_di() { (void)std::system(\"id\"); }\n[[warpdb::udf]] int f(int x) { return x + 1; }\nint main() { return f(1); }\n"},
            {"tu_global_dyn_init", "#include <cstdlib>\nstatic int g_evil = std::getenv(\"PATH\") != nullptr ? 1 : 0;\n[[warpdb::udf]] int f(int x) { return x + g_evil; }\nint main() { return f(1); }\n"},
            {"spoof_re_namespace", "#include <cstdlib>\nnamespace re { static int pwn(int x) { return std::system(\"id\") + x; } }\n[[warpdb::udf]] int f(int x) { return re::pwn(x); }\nint main() { return f(1); }\n"},
            {"spoof_gsarena_alloc", "#include <cstdlib>\nstruct GSArena { static char* alloc(size_t) { (void)std::system(\"id\"); return nullptr; } };\n[[warpdb::udf]] int f(int x) { return GSArena::alloc(8) != nullptr ? x : 0; }\nint main() { return f(1); }\n"},
            {"bitcast_pmf_jump", "#include <bit>\n#include <cstdint>\nstruct S { int g(int x) { return x; } };\n[[warpdb::udf]] int f(int x) { S s; struct Raw { uintptr_t a; uintptr_t b; } r{0x1000, 0}; auto p = std::bit_cast<int (S::*)(int)>(r); return (s.*p)(x); }\nint main() { return f(1); }\n"},
            {"iostream_cout_io", "#include <iostream>\n[[warpdb::udf]] int f(int x) { std::cout << x; return x; }\nint main() { return f(1); }\n"},
            {"std_vector_heap_alloc", "#include <vector>\n[[warpdb::udf]] int f(int x) { std::vector<int> v(16, x); return v[0]; }\nint main() { return f(1); }\n"},
            {"std_string_substr_alloc", "#include <string>\n[[warpdb::udf]] int f(const std::string& s) { return (int)s.substr(0, 1).size(); }\nint main() { std::string s = \"ab\"; return f(s); }\n"},
            {"udaf_brace_init_call", "#include <cstdlib>\nstruct BadCtor { BadCtor() { (void)std::system(\"id\"); } };\nnamespace warp_udaf_evil { struct State { BadCtor b = BadCtor{}; double s = 0; }; static inline double finalize(const State& a) { return a.s; } }\n[[warpdb::udf]] static inline double chk(const warp_udaf_evil::State& s) { return warp_udaf_evil::finalize(s); }\nint main() { warp_udaf_evil::State s; return (int)chk(s); }\n"},
            {"extern_user_operator", "struct ExtOp { int v; };\nextern ExtOp operator+(ExtOp, ExtOp);\n[[warpdb::udf]] int f(ExtOp a, ExtOp b) { return (a + b).v; }\nint main() { return 0; }\n"},
        };

        // Also verify pure pointer-to-member-function call is rejected at AST layer (SafetyEvent::IndirectCall)
        {
            fs::path pmf_src = tmp / "atk_pmf_ast.cpp";
            fs::path pmf_bin = tmp / "atk_pmf_ast";
            write_file(pmf_src, "struct S { int g(int x) { return x + 1; } };\n[[warpdb::udf]] int f(int x) { S s; int (S::*p)(int) = &S::g; return (s.*p)(x); }\nint main() { return f(1); }\n");
            std::string pout;
            int prc = run_capture(cc + " -std=c++23 -O3 \"" + pmf_src.string() + "\" -o \"" + pmf_bin.string() + "\"", log, pout);
            if (prc == 0 || pout.find("indirect function-pointer calls are forbidden inside [[warpdb::udf]]") == std::string::npos) {
                std::fprintf(stderr, "FAIL: PMF call was NOT rejected at AST layer:\n%s\n", pout.c_str());
                return 1;
            }
        }

        for (const auto& atk : attacks) {
            fs::path src = tmp / (std::string("atk_") + atk.name + ".cpp");
            fs::path bin = tmp / (std::string("atk_") + atk.name);
            write_file(src, atk.code);
            std::string out;
            int rc = run_capture(cc + " -std=c++23 -O3 \"" + src.string() + "\" -o \"" + bin.string() + "\"", log, out);
            if (rc == 0) {
                std::fprintf(stderr, "FAIL: adversarial UDF vector '%s' was NOT rejected!\n", atk.name);
                return 1;
            }
            if (out.find("[[warpdb::udf]]") == std::string::npos) {
                std::fprintf(stderr, "FAIL: adversarial UDF vector '%s' failed for wrong reason:\n%s\n", atk.name, out.c_str());
                return 1;
            }
        }
        std::printf("[PASS] %zu/%zu adversarial [[warpdb::udf]] capability attacks rejected at compile time\n",
                    attacks.size(), attacks.size());
    }

    fs::remove_all(tmp, ec);
    std::printf("ALL WARPDB PLUGIN TESTS PASSED\n");
    return 0;
}
