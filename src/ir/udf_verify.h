// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Post-lowering IR capability verifier for [[warpdb::udf]].
// Runs directly on the lowered IR::Module after C++23 syntax, implicit destructors,
// conversion operators, template instantiations, virtual overrides, PMFs, placement new,
// and [[gnu::constructor]] / dynamic global initializers have all lowered to concrete IR.

#pragma once

#include "front/ast.h"
#include "ir/ir.h"
#include "plugin/plugin.h"
#include "targets.h"

namespace Ftl::IR {

namespace udf_detail {

inline StringView strip_colons(StringView s) {
    return s.starts_with("::") ? s.substr(2) : s;
}

inline StringView tail_name(StringView s) {
    usize pos = s.rfind("::");
    return pos == StringView::npos ? s : s.substr(pos + 2);
}

inline bool is_safe_udf_asm(AsmOp k) {
    switch (k) {
        case AsmOp::ConstantP:
        case AsmOp::Trap:
        case AsmOp::Nop:
        case AsmOp::Barrier:
        case AsmOp::X87:
        case AsmOp::Fenv:
        case AsmOp::AtomicLoad:
            return true;
        default:
            return false;
    }
}

inline bool is_allocator_boundary(StringView raw) {
    StringView s = strip_colons(raw);
    StringView b = tail_name(s);
    if (s == "malloc" || s == "calloc" || s == "realloc" || s == "free"
        || s == "aligned_alloc" || s == "posix_memalign" || s == "memalign" || s == "reallocarray"
        || s == "warpdb_host_malloc" || s == "warpdb_host_free"
        || s == "warpdb_host_realloc" || s == "warpdb_host_calloc"
        || s == "warpdb_host_aligned_alloc" || s == "warpdb_host_posix_memalign"
        || s == "__warpcc_jit_aligned_alloc"
        || b == "operator new" || b == "operator new[]" || b == "operator delete" || b == "operator delete[]"
        || s.starts_with("operator new") || s.starts_with("operator delete")
        || s.starts_with("__ftl_alloc") || s.starts_with("__ftl_um_") || s.starts_with("__ftl_node_")
        || s.starts_with("__ftl_malloc") || s.starts_with("__ftl_free") || s.starts_with("__ftl_aligned")
        || s.starts_with("__ftl_wjit_aligned")
        || s.starts_with("__ftl_vec_")
        || s.starts_with("__ftl_str_append") || s.starts_with("__ftl_str_reserve")
        || s.starts_with("__ftl_str_push") || s.starts_with("__ftl_str_cat")
        || s.starts_with("__ftl_str_copy") || s.starts_with("__ftl_str_set")
        || s.starts_with("__ftl_str_fill") || s.starts_with("__ftl_str_splice")
        || s.starts_with("__ftl_str_substr") || s.starts_with("__ftl_str_shrink")
        || s.starts_with("__ftl_str_resize") || s.starts_with("__ftl_str_from_"))
        return true;
    return false;
}

inline bool is_arena_alloc_callee(StringView raw) {
    StringView s = strip_colons(raw);
    return is_allocator_boundary(s) || s == "abort";
}

inline bool is_forbidden_capability_callee(StringView raw) {
    StringView s = strip_colons(raw);
    StringView b = tail_name(s);
    if (s.starts_with("__FTL_NR_")) return true;
    if (s.starts_with("__ftl_printf") || s.starts_with("__ftl_put_") || s.starts_with("__ftl_scan_")
        || s.starts_with("__ftl_fmt_") || s.starts_with("__ftl_thread_") || s.starts_with("__ftl_clone")
        || s.starts_with("__ftl_spawn") || s.starts_with("__ftl_sig_") || s.starts_with("__ftl_exit")
        || s.starts_with("__ftl_linux_load_environ"))
        return true;
    static constexpr StringView kBad[] = {
        "system", "popen", "pclose",
        "execv", "execve", "execvp", "execvpe", "execl", "execlp", "execle", "fexecve",
        "fork", "vfork", "posix_spawn", "posix_spawnp", "clone",
        "open", "openat", "creat", "fopen", "freopen", "fdopen", "fclose", "fread", "fwrite", "fflush",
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
        "pthread_create", "pthread_kill", "pthread_cancel", "longjmp", "siglongjmp", "setjmp"
    };
    for (StringView d : kBad) {
        if (s == d || b == d) return true;
    }
    return false;
}

inline bool is_pure_decl_only_callee(StringView raw) {
    StringView s = strip_colons(raw);
    if (s.empty()) return false;
    static constexpr StringView kOk[] = {
        "__ftl_shared_tls_get", "__ftl_wjit_tls_get", "__warpcc_jit_tls_get",
        "__stack_chk_fail", "__ftl_ovf", "__ftl_assert_fail", "__ftl_ubsan",
        "memcpy", "memmove", "memset", "memcmp", "memchr", "strlen", "strnlen", "strcmp", "strncmp"
    };
    for (StringView ok : kOk) {
        if (s == ok) return true;
    }
    return false;
}

inline bool is_trusted_arena_fn(const Function* f, bool has_arena_attr) {
    if (!f || !has_arena_attr) return false;
    StringView s = strip_colons(f->name);
    return s == "GSArena::alloc" || s == "GSArena::reset" || s == "GSArena::~GSArena"
        || s.starts_with("GSArena::alloc(") || s.starts_with("GSArena::reset(")
        || s.starts_with("GSArena::~GSArena(");
}

inline bool in_udf_user_ns(StringView raw) {
    StringView s = strip_colons(raw);
    return s.starts_with("warp_udaf_") || s.starts_with("warp_udf_");
}

} // namespace udf_detail

inline void verify_warpdb_udfs(const Program& prog, const Module& mod) {
    if (!prog.view) return;
    const Plugin::Program& view = *prog.view;

    Vec<String> root_names;
    bool has_udf_guard = false;
    bool has_arena_attr = false;
    for (const Plugin::Decl* d : view.decls) {
        if (d->is(Plugin::Decl::Kind::Function)) {
            if (d->attr("warpdb", "udf")) {
                has_udf_guard = true;
                if (!d->qualified.empty()) root_names.push_back(d->qualified);
            }
        } else if (d->is(Plugin::Decl::Kind::Class)) {
            if (d->attr("warpdb", "udf")) {
                has_udf_guard = true;
                for (const Plugin::Decl* m : d->members) {
                    if (m->is(Plugin::Decl::Kind::Function) && !m->qualified.empty())
                        root_names.push_back(m->qualified);
                }
            }
            if (d->attr("warpdb", "arena") && (d->qualified == "GSArena" || d->qualified == "::GSArena")) {
                has_arena_attr = true;
            }
        }
    }
    if (!has_udf_guard) return;

    auto report_err = [](const String& msg) {
        Ftl::Diagnostic g;
        g.severity = Ftl::DiagSeverity::Error;
        g.message = msg;
        Ftl::diag_report(std::move(g));
    };

    // 1. Reject ANY [[gnu::constructor]] / [[gnu::destructor]] / __attribute__((constructor/destructor))
    //    regardless of spelling (digraphs, multiline attributes, macros) whenever [[warpdb::udf]] is active.
    if (!prog.init_fns.empty()) {
        for (const Func* f : prog.init_fns) {
            String nm = f ? String(interner().name(f->name)) : String("<init>");
            report_err("constructor/destructor attribute on '" + nm
                       + "' is forbidden when [[warpdb::udf]] is active");
        }
    }

    // 2. Collect IR root functions matching [[warpdb::udf]] decls + warp_udf_* / warp_udaf_* namespaces.
    // Track visited keyed by (Function*, arena_ctx) so a function audited in arena_ctx is still re-audited if reached outside it.
    UnorderedSet<const Function*> visited_strict;
    UnorderedSet<const Function*> visited_arena;
    Vec<Pair<const Function*, bool>> work; // (fn, inside_trusted_arena)

    auto enqueue = [&](const Function* f, bool arena_ctx) {
        if (!f) return;
        auto& vis = arena_ctx ? visited_arena : visited_strict;
        if (vis.insert(f).second) work.push_back({f, arena_ctx});
    };

    auto matches_root = [&](const Function* f) -> bool {
        if (!f || f->is_runtime) return false;
        StringView fn = udf_detail::strip_colons(f->name);
        if (udf_detail::in_udf_user_ns(fn)) return true;
        for (const String& rn : root_names) {
            StringView r = udf_detail::strip_colons(rn);
            if (fn == r) return true;
            if (fn.starts_with(r) && fn.size() > r.size()
                && (fn[r.size()] == '(' || fn[r.size()] == '<' || fn[r.size()] == '.' || fn[r.size()] == '$'))
                return true;
        }
        return false;
    };

    for (const Function* f : mod.funcs) {
        if (matches_root(f)) enqueue(f, false);
    }

    // 3. Exhaustive post-lowering IR walk across every reachable function from [[warpdb::udf]] roots.
    while (!work.empty()) {
        auto [fn, in_arena] = work.back();
        work.pop_back();
        bool arena_ctx = in_arena || udf_detail::is_trusted_arena_fn(fn, has_arena_attr);

        for (const Block* b : fn->blocks) {
            for (const Inst* ins : b->insts) {
                if (ins->dead) continue;
                if (ins->op == Op::Syscall) {
                    AsmOp kind = asm_kind(ins);
                    if (!udf_detail::is_safe_udf_asm(kind)) {
                        report_err("inline assembly or raw syscall is forbidden inside [[warpdb::udf]] (in '"
                                   + fn->name + "')");
                    }
                    continue;
                }
                if (ins->op != Op::Call) continue;

                const Function* callee = ins->callee;
                if (!callee || callee->dispatch_arg >= 0) {
                    report_err("indirect, virtual, or pointer-to-member call is forbidden inside [[warpdb::udf]] (in '"
                               + fn->name + "')");
                    continue;
                }

                // Pure TLS/compiler/math-barrier hooks that never perform user-visible side effects
                if (udf_detail::is_pure_decl_only_callee(callee->name)) continue;
                if (callee->is_runtime && (callee->name == "__ftl_opaque" || callee->name == "__ftl_force_eval"
                    || callee->name == "__ftl_fma_check")) continue;

                // Explicit allocator boundary (blocked everywhere except inside [[warpdb::arena]] GSArena)
                if (udf_detail::is_allocator_boundary(callee->name)) {
                    if (arena_ctx) continue;
                    report_err("heap allocation via '" + callee->name
                               + "' is forbidden inside [[warpdb::udf]] (reached from '" + fn->name + "')");
                    continue;
                }

                // Explicit OS/IO/exec/env/net/dl/thread capability boundary
                if (udf_detail::is_forbidden_capability_callee(callee->name)) {
                    if (arena_ctx && callee->name == "abort") continue;
                    report_err("call to forbidden function '" + callee->name
                               + "' is blocked by [[warpdb::udf]] capability policy (reached from '" + fn->name + "')");
                    continue;
                }

                // External host import or OS syscall wrapper
                if (mod.host_imports.contains(callee) || target_host_function(callee->name)) {
                    if (arena_ctx && udf_detail::is_arena_alloc_callee(callee->name)) continue;
                    report_err("external/OS call to '" + callee->name
                               + "' is forbidden inside [[warpdb::udf]] (reached from '" + fn->name + "')");
                    continue;
                }

                // Declaration-only / external function with no IR body
                if (callee->blocks.empty()) {
                    report_err("external call to '" + callee->name
                               + "' is not allowlisted inside [[warpdb::udf]] (reached from '" + fn->name + "')");
                    continue;
                }

                // Any function with an IR body (user code, templates, stdlib inline methods, destructors,
                // conversion operators, lambdas, re::*, etc.): walk its lowered IR body transitively!
                bool next_arena = arena_ctx || udf_detail::is_trusted_arena_fn(callee, has_arena_attr);
                enqueue(callee, next_arena);
            }
        }
    }

    // 4. Audit global initializer (__ftl_global_init in executables & mod.global_init in shared/WJIT)
    //    to catch dynamic TU-level global initializers / breakout globals.
    const Function* gi = mod.global_init ? mod.global_init : find_function(mod, "__ftl_global_init");
    if (gi) {
        UnorderedSet<const Function*> init_seen;
        Vec<const Function*> init_work;
        init_seen.insert(gi);
        init_work.push_back(gi);

        while (!init_work.empty()) {
            const Function* fn = init_work.back();
            init_work.pop_back();
            for (const Block* b : fn->blocks) {
                for (const Inst* ins : b->insts) {
                    if (ins->dead) continue;
                    if (ins->op == Op::Syscall) {
                        AsmOp kind = asm_kind(ins);
                        if (!udf_detail::is_safe_udf_asm(kind)) {
                            report_err("inline assembly or raw syscall in global initializer is forbidden when [[warpdb::udf]] is active");
                        }
                        continue;
                    }
                    if (ins->op != Op::Call) continue;
                    const Function* callee = ins->callee;
                    if (!callee || callee->dispatch_arg >= 0) {
                        report_err("indirect call in global initializer is forbidden when [[warpdb::udf]] is active");
                        continue;
                    }
                    if (udf_detail::is_pure_decl_only_callee(callee->name)) continue;
                    if (callee->is_runtime && (callee->name == "__ftl_opaque" || callee->name == "__ftl_force_eval"
                        || callee->name == "__ftl_fma_check")) continue;
                    if (udf_detail::in_udf_user_ns(callee->name)) {
                        report_err("dynamic global initializer calling '" + callee->name
                                   + "' is forbidden when [[warpdb::udf]] is active");
                        continue;
                    }
                    if (udf_detail::is_forbidden_capability_callee(callee->name)
                        || target_host_function(callee->name)) {
                        report_err("forbidden call to '" + callee->name
                                   + "' in global initializer is blocked when [[warpdb::udf]] is active");
                        continue;
                    }
                    if (!callee->blocks.empty() && !udf_detail::is_allocator_boundary(callee->name)
                        && init_seen.insert(callee).second) {
                        init_work.push_back(callee);
                    }
                }
            }
        }
    }
}

} // namespace Ftl::IR
