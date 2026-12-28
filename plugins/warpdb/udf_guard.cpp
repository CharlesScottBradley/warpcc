// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
//
// Compile-time AST capability checker plugin for WarpDB inline C++23 UDFs/UDAFs.
// Inspects every function/method annotated [[warpdb::udf]] and walks its resolved
// call graph transitively, rejecting OS/IO/exec/memory/FFI/asm/fnptr escapes
// before machine code generation.

#include "plugin/plugin.h"

namespace Ftl::Plugins::WarpdbUdf {

using Ftl::Plugin::CallSite;
using Ftl::Plugin::Decl;
using Ftl::Plugin::Diags;
using Ftl::Plugin::Program;
using Ftl::Plugin::Type;

namespace {

bool is_funcptr_type(const Type* t, int depth = 0) {
    if (!t || depth > 8) return false;
    if (t->kind == Type::Kind::Pointer && t->base && t->base->kind == Type::Kind::Function) return true;
    if (t->kind == Type::Kind::Function) return true;
    if (t->kind == Type::Kind::Pointer || t->kind == Type::Kind::Reference || t->kind == Type::Kind::Array)
        return is_funcptr_type(t->base, depth + 1);
    return false;
}

StringView strip_prefix(StringView s, StringView p) {
    return s.starts_with(p) ? s.substr(p.size()) : s;
}

StringView unqualified_tail(StringView s) {
    usize pos = s.rfind("::");
    return pos == StringView::npos ? s : s.substr(pos + 2);
}

bool is_explicitly_forbidden(StringView raw) {
    StringView s = strip_prefix(raw, "::");
    StringView base = unqualified_tail(s);
    if (s == "operator new" || s == "operator new[]" || s == "operator delete" || s == "operator delete[]"
        || base == "operator new" || base == "operator new[]")
        return true;
    if (s.starts_with("std::thread") || s.starts_with("std::jthread") || s.starts_with("std::async")
        || s.starts_with("std::ifstream") || s.starts_with("std::ofstream") || s.starts_with("std::fstream")
        || s.starts_with("std::filesystem") || s.starts_with("std::basic_fstream")
        || s.starts_with("std::basic_ifstream") || s.starts_with("std::basic_ofstream"))
        return true;
    static constexpr StringView kDeny[] = {
        "system", "popen", "pclose",
        "execv", "execve", "execvp", "execvpe", "execl", "execlp", "execle", "fexecve",
        "fork", "vfork", "posix_spawn", "posix_spawnp", "clone",
        "open", "openat", "creat", "fopen", "freopen", "fdopen", "fclose", "fread", "fwrite",
        "remove", "rename", "renameat", "unlink", "unlinkat", "rmdir", "mkdir", "chmod", "fchmod",
        "chown", "fchown", "link", "symlink", "readlink", "chdir", "fchdir", "chroot",
        "socket", "connect", "bind", "listen", "accept", "accept4", "send", "sendto", "sendmsg",
        "recv", "recvfrom", "recvmsg", "getaddrinfo", "gethostbyname", "setsockopt", "getsockopt",
        "dlopen", "dlsym", "dlclose", "dladdr",
        "mmap", "munmap", "mprotect", "mremap", "shm_open", "shm_unlink", "memfd_create",
        "syscall", "kill", "tkill", "tgkill", "raise", "signal", "sigaction", "sigprocmask",
        "exit", "_exit", "_Exit", "abort", "quick_exit", "atexit", "at_quick_exit",
        "getenv", "secure_getenv", "setenv", "unsetenv", "putenv",
        "printf", "fprintf", "vprintf", "vfprintf", "puts", "fputs", "putchar", "fputc",
        "scanf", "fscanf", "sscanf", "fgets", "gets", "getchar",
        "read", "write", "pread", "pwrite", "readv", "writev", "ioctl", "fcntl", "pipe", "pipe2",
        "dup", "dup2", "dup3", "close", "lseek", "fsync", "fdatasync", "truncate", "ftruncate",
        "setuid", "setgid", "seteuid", "setegid", "ptrace", "mknod", "mount", "umount",
        "tmpfile", "mkstemp", "mkdtemp", "tempnam", "tmpnam",
        "malloc", "calloc", "realloc", "free", "aligned_alloc", "posix_memalign",
        "pthread_create", "pthread_kill", "pthread_cancel", "longjmp", "siglongjmp", "setjmp"
    };
    for (StringView d : kDeny) {
        if (base == d || s == d) return true;
    }
    return false;
}

bool is_allowlisted_external(StringView raw) {
    StringView s = strip_prefix(raw, "::");
    if (s.empty()) return false;
    if (is_explicitly_forbidden(s)) return false;

    // Compile-time regex plugin support namespace (bodies are still exhaustively audited post-lowering by IR::verify_warpdb_udfs)
    // and local closure invocations (closure body calls are rolled up into the enclosing Decl::calls by view.cpp).
    if (s.starts_with("re::") || s == "(lambda)::operator()" || s.ends_with("::(lambda)::operator()"))
        return true;

    // Pure standard value/view container methods (no I/O, no threads, no filesystem).
    auto starts_safe_type = [&](StringView p) {
        return s.starts_with(p);
    };
    if (starts_safe_type("std::string_view::") || starts_safe_type("std::basic_string_view<")
        || starts_safe_type("std::span<") || starts_safe_type("std::array<")
        || starts_safe_type("std::pair<") || starts_safe_type("std::tuple<")
        || starts_safe_type("std::optional<") || starts_safe_type("std::numeric_limits<")
        || starts_safe_type("GSView::") || starts_safe_type("DiskGS::"))
        return true;

    // Read-only std::string inspection methods.
    if (s.starts_with("std::string::") || s.starts_with("std::basic_string<")) {
        StringView m = unqualified_tail(s);
        static constexpr StringView kStrOk[] = {
            "size", "length", "empty", "data", "c_str", "substr", "find", "rfind",
            "find_first_of", "find_last_of", "starts_with", "ends_with", "contains",
            "compare", "front", "back", "at", "begin", "end", "cbegin", "cend",
            "operator[]", "operator==", "operator!=", "operator<", "operator<=", "operator>", "operator>="
        };
        for (StringView k : kStrOk)
            if (m == k) return true;
        return false;
    }

    // Pure arithmetic/comparison/indexing operators (excluding new/delete and stream << / >>).
    StringView tail = unqualified_tail(s);
    if (tail.starts_with("operator")) {
        static constexpr StringView kOps[] = {
            "operator+", "operator-", "operator*", "operator/", "operator%",
            "operator&", "operator|", "operator^", "operator~",
            "operator==", "operator!=", "operator<", "operator<=", "operator>", "operator>=",
            "operator<=>", "operator&&", "operator||", "operator!",
            "operator+=", "operator-=", "operator*=", "operator/=", "operator%=",
            "operator&=", "operator|=", "operator^=", "operator<<=", "operator>>=",
            "operator++", "operator--", "operator[]", "operator bool", "operator="
        };
        for (StringView op : kOps)
            if (tail == op) return true;
        return false;
    }

    // Strip std:: or __builtin_ prefix (and trailing template args like clamp<double>) for pure scalar math/bit/string builtins.
    StringView name = strip_prefix(s, "std::");
    if (usize lt = name.find('<'); lt != StringView::npos) name = name.substr(0, lt);
    StringView bname = strip_prefix(name, "__builtin_");

    static constexpr StringView kPureFuncs[] = {
        // Pure math (<cmath>, <cstdlib> abs)
        "abs", "labs", "llabs", "fabs", "fabsf", "fabsl",
        "fmod", "fmodf", "remainder", "remainderf", "remquo",
        "fma", "fmaf", "fmax", "fmaxf", "fmin", "fminf", "fdim", "fdimf",
        "exp", "expf", "exp2", "exp2f", "expm1", "expm1f",
        "log", "logf", "log10", "log10f", "log2", "log2f", "log1p", "log1pf",
        "pow", "powf", "sqrt", "sqrtf", "cbrt", "cbrtf", "hypot", "hypotf",
        "sin", "sinf", "cos", "cosf", "tan", "tanf",
        "asin", "asinf", "acos", "acosf", "atan", "atanf", "atan2", "atan2f",
        "sinh", "sinhf", "cosh", "coshf", "tanh", "tanhf",
        "asinh", "asinhf", "acosh", "acoshf", "atanh", "atanhf",
        "erf", "erff", "erfc", "erfcf", "tgamma", "tgammaf", "lgamma", "lgammaf",
        "ceil", "ceilf", "floor", "floorf", "trunc", "truncf", "round", "roundf",
        "lround", "lroundf", "llround", "llroundf", "nearbyint", "nearbyintf", "rint", "rintf",
        "copysign", "copysignf", "nan", "nanf", "isfinite", "isinf", "isnan", "isnormal",
        "signbit", "fpclassify", "lerp", "midpoint",
        // Pure algorithm/numeric/utility/bit
        "min", "max", "clamp", "minmax", "swap", "move", "forward",
        "gcd", "lcm", "countl_zero", "countr_zero", "countl_one", "countr_one",
        "popcount", "bit_width", "bit_ceil", "bit_floor", "has_single_bit",
        "rotl", "rotr", "byteswap", "bit_cast",
        "clz", "clzl", "clzll", "ctz", "ctzl", "ctzll",
        "popcountl", "popcountll", "bswap16", "bswap32", "bswap64",
        "expect", "expect_with_probability", "unpredictable",
        // Pure character/read-only string inspection & standard byte copies
        "isalpha", "isdigit", "isalnum", "isspace", "isupper", "islower", "isxdigit",
        "ispunct", "isprint", "iscntrl", "tolower", "toupper",
        "strlen", "strnlen", "memcmp", "memchr", "strcmp", "strncmp", "memcpy", "memmove",
        // Explicit WarpDB pure read/value runtime helpers
        "gs_ptr", "gs_len", "gs_sv", "gs_bytes", "gs_eq", "gs_cmp", "gs_hash", "gs_like", "gs_ilike",
        "gs_contains", "gs_starts_with", "gs_ends_with", "gs_lit", "gs_from_cstr", "gs_make_owned",
        "gs_concat", "gs_lower", "gs_upper", "gs_trim", "gs_substr", "gs_utf8_len",
        "warp_udf_sv", "warp_make_gs", "warp_upper", "warp_lower", "warp_substr",
        "warp_date_year", "warp_date_month", "warp_date_day",
        "warp_ts_year", "warp_ts_month", "warp_ts_day", "warp_ts_hour", "warp_ts_minute", "warp_ts_second"
    };
    for (StringView k : kPureFuncs) {
        if (name == k || bname == k) return true;
    }
    return false;
}

bool in_warp_udf_ns(const Decl* d) {
    if (!d) return false;
    if (d->qualified.starts_with("warp_udaf_") || d->qualified.starts_with("warp_udf_")) return true;
    for (const Decl* p = d->parent; p; p = p->parent) {
        if (p->is(Decl::Kind::Namespace)
            && (p->name.starts_with("warp_udaf_") || p->qualified.starts_with("warp_udaf_")
                || p->name.starts_with("warp_udf_") || p->qualified.starts_with("warp_udf_")))
            return true;
    }
    return false;
}

bool is_safe_builtin_class(const Decl* cls) {
    if (!cls) return false;
    StringView s = strip_prefix(cls->qualified, "::");
    if (cls->attr("warpdb", "arena") && s == "GSArena") return true;
    return s == "GSView" || s == "DiskGS";
}

void check_udf_program(const Program& prog, Diags& diags) {
    Vec<const Decl*> roots;
    Vec<const Decl*> seed_classes;
    UnorderedMap<StringView, Vec<const Decl*>> by_name;
    UnorderedMap<String, Vec<const Decl*>> by_qual;

    for (const Decl* d : prog.decls) {
        if (d->is(Decl::Kind::Function)) {
            if (!d->name.empty()) by_name[d->name].push_back(d);
            if (!d->qualified.empty()) by_qual[d->qualified].push_back(d);
            if (d->attr("warpdb", "udf")) roots.push_back(d);
        } else if (d->is(Decl::Kind::Class) && d->attr("warpdb", "udf")) {
            seed_classes.push_back(d);
            for (const Decl* m : d->members)
                if (m->is(Decl::Kind::Function)) roots.push_back(m);
        }
    }
    if (roots.empty() && seed_classes.empty()) return;

    UnorderedSet<const Decl*> visited;
    UnorderedSet<const Decl*> visited_classes;
    Vec<const Decl*> work;
    auto push = [&](const Decl* d) {
        if (d && visited.insert(d).second) work.push_back(d);
    };

    auto audit_class_decl = [&](auto& self_cls, const Decl* cls) -> void {
        if (!cls || !cls->is(Decl::Kind::Class)) return;
        if (is_safe_builtin_class(cls)) return;
        if (!visited_classes.insert(cls).second) return;
        for (const Decl* m : cls->members) {
            if (m->is(Decl::Kind::Function)) {
                push(m);
            } else if (m->is(Decl::Kind::Class)) {
                self_cls(self_cls, m);
            } else if (m->is(Decl::Kind::Variable) && !m->is_constexpr) {
                diags.error(m->pos, "non-constexpr static member '" + m->qualified
                                        + "' is forbidden inside [[warpdb::udf]]");
            }
        }
        for (const Ftl::Plugin::Field& fld : cls->fields) {
            if (!fld.init.empty() && fld.init.find('(') != String::npos) {
                diags.error(fld.pos, "call expression in default member initializer '" + String(fld.name)
                                         + "' is forbidden inside [[warpdb::udf]]");
            }
            const Type* ft = fld.type;
            for (int depth = 0; ft && depth < 8; ++depth) {
                if (ft->decl && ft->decl->is(Decl::Kind::Class)) self_cls(self_cls, ft->decl);
                if (ft->kind == Type::Kind::Pointer || ft->kind == Type::Kind::Reference || ft->kind == Type::Kind::Array)
                    ft = ft->base;
                else
                    break;
            }
        }
        for (const Type* base : cls->bases) {
            if (base && base->decl && base->decl->is(Decl::Kind::Class)) self_cls(self_cls, base->decl);
        }
    };

    auto audit_type_classes = [&](auto& self_ty, const Type* t, int depth) -> void {
        if (!t || depth > 8) return;
        if (t->decl && t->decl->is(Decl::Kind::Class)) audit_class_decl(audit_class_decl, t->decl);
        if (t->base) self_ty(self_ty, t->base, depth + 1);
        for (const Ftl::Plugin::TemplateArg& ta : t->args) {
            if (ta.type) self_ty(self_ty, ta.type, depth + 1);
        }
    };

    for (const Decl* r : roots) push(r);
    for (const Decl* c : seed_classes) audit_class_decl(audit_class_decl, c);

    // Defense-in-depth across TU when [[warpdb::udf]] is active:
    // 1. Audit all functions, classes, and reject non-constexpr variables inside warp_udaf_* namespaces.
    // 2. Reject [[gnu::constructor]] / [[gnu::destructor]] init-priority escapes anywhere in the TU.
    for (const Decl* d : prog.decls) {
        if (d->is(Decl::Kind::Function)) {
            bool has_init_attr = d->attr("gnu", "constructor") || d->attr("gnu", "destructor")
                || d->attr("", "constructor") || d->attr("", "destructor");
            if (!has_init_attr && d->pos) {
                String ln = Ftl::Plugin::source_line(d->pos);
                if (ln.find("gnu::constructor") != String::npos || ln.find("gnu::destructor") != String::npos
                    || ln.find("constructor)") != String::npos || ln.find("destructor)") != String::npos
                    || ln.find("__constructor__") != String::npos || ln.find("__destructor__") != String::npos) {
                    has_init_attr = true;
                }
            }
            if (has_init_attr) {
                diags.error(d->pos, "constructor/destructor attribute on '" + d->qualified
                                        + "' is forbidden when [[warpdb::udf]] is active");
            }
            if (in_warp_udf_ns(d)) push(d);
        } else if (d->is(Decl::Kind::Class)) {
            if (in_warp_udf_ns(d)) audit_class_decl(audit_class_decl, d);
        } else if (d->is(Decl::Kind::Variable)) {
            if (in_warp_udf_ns(d)) {
                if (!d->is_constexpr) {
                    diags.error(d->pos, "non-constexpr namespace variable '" + d->qualified
                                            + "' is forbidden inside [[warpdb::udf]]");
                }
                audit_type_classes(audit_type_classes, d->type, 0);
            }
        }
    }

    while (!work.empty()) {
        const Decl* fn = work.back();
        work.pop_back();

        // Audit user classes referenced in return type and parameter types (catching implicit ctors/dtors).
        audit_type_classes(audit_type_classes, fn->type, 0);
        for (const Ftl::Plugin::Param& p : fn->params) {
            audit_type_classes(audit_type_classes, p.type, 0);
        }

        // Check parameter and return types for function pointers.
        if (fn->type && is_funcptr_type(fn->type->base)) {
            diags.error(fn->pos, "returning a function pointer is forbidden inside [[warpdb::udf]]");
        }
        for (const Ftl::Plugin::Param& p : fn->params) {
            if (is_funcptr_type(p.type)) {
                diags.error(fn->pos, "function-pointer parameter '" + String(p.name)
                                         + "' is forbidden inside [[warpdb::udf]]");
            }
        }

        // Audit every resolved and unresolved call site in the AST.
        for (const CallSite& cs : fn->calls) {
            for (const Type* at : cs.args) audit_type_classes(audit_type_classes, at, 0);
            if (cs.name == "__warpcc_inline_asm") {
                diags.error(cs.pos, "inline assembly is forbidden inside [[warpdb::udf]]");
                continue;
            }
            if (cs.name == "__warpcc_indirect_call") {
                diags.error(cs.pos, "indirect function-pointer calls are forbidden inside [[warpdb::udf]]");
                continue;
            }
            if (cs.name == "__warpcc_int_to_ptr_cast") {
                diags.error(cs.pos, "integer-to-pointer casts are forbidden inside [[warpdb::udf]]");
                continue;
            }
            if (cs.name == "__warpcc_funcptr_cast") {
                diags.error(cs.pos, "function-pointer casts are forbidden inside [[warpdb::udf]]");
                continue;
            }

            if (is_explicitly_forbidden(cs.name)) {
                diags.error(cs.pos, "call to forbidden function '" + cs.name
                                        + "' is blocked by [[warpdb::udf]] capability policy");
                continue;
            }

            if (cs.callee) {
                if (cs.callee->parent && cs.callee->parent->attr("warpdb", "arena")
                    && (cs.callee->qualified == "GSArena::alloc" || cs.callee->qualified == "::GSArena::alloc"))
                    continue;
                if (cs.callee->has_body) {
                    push(cs.callee);
                    continue;
                }
                // External declaration (no body in TU): must satisfy strict allowlist.
                if (is_allowlisted_external(cs.callee->qualified) || is_allowlisted_external(cs.name))
                    continue;
                diags.error(cs.pos, "external call to '" + cs.name
                                        + "' is not allowlisted inside [[warpdb::udf]]");
                continue;
            }

            // Unresolved/template/builtin call site: check user helpers by qualified/short name first.
            if (auto it = by_qual.find(cs.name); it != by_qual.end()) {
                bool any_body = false;
                for (const Decl* cand : it->second) {
                    if (cand->has_body) push(cand), any_body = true;
                }
                if (any_body) continue;
            }
            StringView bare = strip_prefix(cs.name, "::");
            if (auto it = by_name.find(bare); it != by_name.end()) {
                bool any_body = false;
                for (const Decl* cand : it->second) {
                    if (cand->has_body) push(cand), any_body = true;
                }
                if (any_body) continue;
            }

            if (is_allowlisted_external(cs.name)) continue;

            diags.error(cs.pos, "call to '" + cs.name
                                    + "' is not allowlisted inside [[warpdb::udf]]");
        }
    }
}

}  // namespace

}  // namespace Ftl::Plugins::WarpdbUdf

FTLC_PLUGIN({
    .name = "warpdb",
    .check = Ftl::Plugins::WarpdbUdf::check_udf_program,
    .attributes = {"udf", "arena"},
});
