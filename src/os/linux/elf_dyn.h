// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Modular dynamic ELF64 emitter (ET_DYN .so + dynamic ET_EXEC with PT_INTERP/PT_DYNAMIC/GOT/stubs) for warpcc/FTLC.

#pragma once

#include "backend/backend.h"

namespace Ftl::Backend {

namespace dyn_elf {

inline u32 elf_hash(StringView name) {
    u32 h = 0;
    for (u8 c : name) {
        h = (h << 4) + c;
        u32 g = h & 0xf0000000u;
        if (g) h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

inline u64 align_up(u64 v, u64 a) { return (v + a - 1) & ~(a - 1); }

inline void write_dynamic_elf(const char* path, LinkImage& img, IR::Module& m) {
    using namespace IR;
    const u64 page = os_info.max_page;
    const bool is_shared = img.shared;
    const bool is_a64 = arch_info.arch == Arch::A64;
    const u64 image_base = is_shared ? 0 : 0x400000ULL;

    // Collect live globals/strings and external imports
    Vec<u8> glob_live(m.globals.size(), 0), str_live(m.strings.size(), 0);
    Vec<i32> work;
    auto mark_live = [&](bool is_string, i32 idx) {
        if (idx < 0) return;
        if (is_string) {
            str_live[idx] = 1;
        } else if (!glob_live[idx]) {
            glob_live[idx] = 1;
            work.push_back(idx);
        }
    };

    struct Imp {
        String lib;
        String sym;
    };
    Vec<Imp> imports;
    Vec<String> needed_libs;
    UnorderedMap<const Function*, usize> import_index;

    for (const Reloc& r : img.relocs) {
        if (r.kind == RelocKind::A64Call26 || r.kind == RelocKind::CallRel32) {
            if (r.func && r.func->text_pos < 0) {
                auto it = m.host_imports.find(r.func);
                bool is_host = it != m.host_imports.end() || target_host_function(r.func->name);
                if (is_host && import_index.try_emplace(r.func, imports.size()).second) {
                    String lib = it != m.host_imports.end() ? it->second.first : String(target_host_prefixes[0].module);
                    String sym = it != m.host_imports.end()
                        ? it->second.second
                        : r.func->name.substr(target_host_prefixes[0].prefix.size());
                    if (!lib.empty() && !contains(needed_libs, lib)) needed_libs.push_back(lib);
                    imports.push_back({std::move(lib), std::move(sym)});
                }
            }
            continue;
        }
        if (r.kind == RelocKind::Abs32 || r.kind == RelocKind::Rel32 || r.kind == RelocKind::TpOff32
            || r.kind == RelocKind::A64MovAbs32 || r.kind == RelocKind::A64MovTpOff32
            || r.kind == RelocKind::A64Adr21 || r.kind == RelocKind::A64Literal19
            || r.kind == RelocKind::A64AdrPage21 || r.kind == RelocKind::A64Lo12
            || r.kind == RelocKind::ImageOff32 || r.kind == RelocKind::A64TpSub12) {
            mark_live(r.is_string, r.index);
        }
    }
    for (const auto& [g, _] : m.host_data_exports)
        if (g >= 0 && usize(g) < m.globals.size() && !m.globals[g].tls) mark_live(false, g);
    while (!work.empty()) {
        i32 g = take_back(work);
        for (const auto& r : m.globals[g].relocs) {
            if (r.global_index >= 0) mark_live(false, r.global_index);
            else if (r.string_index >= 0) mark_live(true, r.string_index);
        }
    }

    // Program headers:
    // Shared (.so): PT_LOAD(RX), PT_LOAD(R), PT_LOAD(RW), PT_DYNAMIC, PT_GNU_STACK => 5 phdrs
    // Dynamic exe:  PT_PHDR, PT_INTERP, PT_LOAD(RX), PT_LOAD(R), PT_LOAD(RW), PT_DYNAMIC, PT_GNU_STACK => 7 phdrs
    const u16 n_phdrs = is_shared ? 5 : 7;
    const usize ehdr_phdr_size = 64 + usize(n_phdrs) * 56;
    const usize text_align = max<usize>(16, img.code_align);
    const usize text_off = is_shared ? text_start(img) : align_up(ehdr_phdr_size, text_align);
    const u64 text_addr = image_base + text_off;

    const usize stub_size = is_a64 ? 12 : 6;
    const usize stubs_off = align_up(text_off + img.code_size, 16);
    const u64 stubs_addr = image_base + stubs_off;
    const usize stubs_bytes = imports.size() * stub_size;
    const usize rx_end = stubs_off + stubs_bytes;

    // Compute exact function sizes from sorted text offsets
    Vec<Pair<usize, const Function*>> emitted_fns;
    for (const Function* f : m.funcs)
        if (f->text_pos >= 0) emitted_fns.push_back({usize(f->text_pos), f});
    stable_sort(emitted_fns, [](const auto& a, const auto& b) { return a.first < b.first; });
    UnorderedMap<const Function*, u64> fn_sizes;
    for (usize k = 0; k < emitted_fns.size(); ++k) {
        u64 sz = (k + 1 < emitted_fns.size() ? emitted_fns[k + 1].first : img.code_size) - emitted_fns[k].first;
        fn_sizes.try_emplace(emitted_fns[k].second, sz);
    }

    // Build exported symbol list (functions from host_exports + data globals from host_data_exports)
    struct ExpSym {
        String name;
        u64 addr;
        u64 size;
        i32 glob_idx;
        i32 is_data;
    };
    Vec<ExpSym> exports;
    for (const auto& [f, name] : m.host_exports) {
        if (f->text_pos >= 0) {
            auto it = fn_sizes.find(f);
            u64 sz = it != fn_sizes.end() ? it->second : 0;
            exports.push_back({name, text_addr + u64(f->text_pos), sz, -1, 0});
        }
    }
    for (const auto& [g_idx, name] : m.host_data_exports) {
        if (g_idx >= 0 && usize(g_idx) < m.globals.size() && glob_live[g_idx] && !m.globals[g_idx].tls) {
            exports.push_back({name, 0, m.globals[g_idx].size, g_idx, 1});
        }
    }
    sort(exports, [](const ExpSym& a, const ExpSym& b) { return a.name < b.name; });
    exports.erase(std::unique(exports.begin(), exports.end(),
                              [](const ExpSym& a, const ExpSym& b) { return a.name == b.name; }),
                  exports.end());

    // Build .dynstr and .dynsym (index 0 = NULL, then exports, then undefined imports)
    String dynstr(1, '\0');
    auto add_dynstr = [&](StringView s) -> u32 {
        u32 at = u32(dynstr.size());
        dynstr.append(s.data(), s.size());
        dynstr.push_back('\0');
        return at;
    };
    Vec<u32> needed_str_off;
    for (const String& lib : needed_libs) needed_str_off.push_back(add_dynstr(lib));
    u32 soname_str_off = 0;
    if (is_shared) {
        String sn = img.install_name;
        if (sn.empty()) {
            StringView pv(path);
            usize sl = pv.rfind('/');
            sn = String(sl == StringView::npos ? pv : pv.substr(sl + 1));
        }
        soname_str_off = add_dynstr(sn);
    }
    u32 runpath_str_off = 0;
    if (!img.rpaths.empty()) {
        String rp;
        for (usize i = 0; i < img.rpaths.size(); ++i) {
            if (i) rp.push_back(':');
            rp += img.rpaths[i];
        }
        runpath_str_off = add_dynstr(rp);
    }

    struct DynSym {
        u64 value;
        u64 size;
        u32 name_off;
        u16 shndx;
        u8 info;
        u8 other;
    };
    Vec<DynSym> dynsyms;
    dynsyms.push_back({0, 0, 0, 0, 0, 0}); // STN_UNDEF
    for (const ExpSym& e : exports) {
        u32 off = add_dynstr(e.name);
        u8 info = u8((1u << 4) | (e.is_data ? 1u : 2u)); // STB_GLOBAL | (STT_OBJECT or STT_FUNC)
        dynsyms.push_back({e.addr, e.size, off, u16(e.is_data ? 0 : 1), info, 0});
    }
    const u32 first_import_sym = u32(dynsyms.size());
    for (const Imp& imp : imports) {
        u32 off = add_dynstr(imp.sym);
        dynsyms.push_back({0, 0, off, 0, u8((1u << 4) | 2u), 0}); // STB_GLOBAL | STT_FUNC, SHN_UNDEF
    }

    // Build SysV DT_HASH table
    const u32 nchain = u32(dynsyms.size());
    const u32 nbucket = max<u32>(1, nchain);
    Vec<u32> hash_tbl(2 + nbucket + nchain, 0);
    hash_tbl[0] = nbucket;
    hash_tbl[1] = nchain;
    for (u32 i = 1; i < nchain; ++i) {
        StringView sym_name(dynstr.c_str() + dynsyms[i].name_off);
        u32 b = elf_hash(sym_name) % nbucket;
        hash_tbl[2 + nbucket + i] = hash_tbl[2 + b];
        hash_tbl[2 + b] = i;
    }

    // Decide read-only vs writable globals
    // In ET_DYN (.so), globals containing pointer relocations must be in writable RW segment so R_*_RELATIVE can patch them!
    Vec<u8> ro_glob(m.globals.size(), 0);
    for (usize i = 0; i < m.globals.size(); ++i) {
        bool has_relocs = !m.globals[i].relocs.empty();
        ro_glob[i] = m.globals[i].readonly && !m.globals[i].zero && !m.globals[i].tls && (!is_shared || !has_relocs);
    }
    for (i32 g : m.const_pool) {
        if (!is_shared || m.globals[g].relocs.empty()) ro_glob[g] = 1;
    }

    // Count RELATIVE relocations needed for RW segment:
    // 1 for init_array (if shared) + optional 1 for fini_array + 1 for TCB self-pointer (if shared) + all live global relocs (if shared) + imports (GLOB_DAT)
    const Function* shared_fini = is_shared ? find_function(m, "__ftl_shared_fini") : nullptr;
    const bool has_fini = is_shared && shared_fini && shared_fini->text_pos >= 0;
    usize n_rel_ptrs = 0;
    if (is_shared) {
        n_rel_ptrs += has_fini ? 3 : 2; // init_array[0] + optional fini_array[0] + tcb[0]
        for (usize i = 0; i < m.globals.size(); ++i) {
            const auto& g = m.globals[i];
            if (g.zero || !glob_live[i]) continue;
            n_rel_ptrs += g.relocs.size();
            if (g.tls) n_rel_ptrs += g.relocs.size();
            if (g.name == "__ftl_tls_info" && g.size == 40) n_rel_ptrs += 2;
        }
    }
    const usize n_rela = n_rel_ptrs + imports.size();

    // Lay out Read-Only PT_LOAD segment (R):
    // [.interp (if exe)] [.hash] [.dynsym] [.dynstr] [.rela.dyn] [.rodata strings & ro globals]
    const usize ro_seg_off = align_up(rx_end, 16);
    const u64 ro_seg_addr = align_up(image_base + rx_end, page) + (ro_seg_off & (page - 1));
    Vec<u8> ro;
    auto ro_align = [&](usize a) {
        while ((ro_seg_addr + ro.size()) % a) ro.push_back(0);
    };
    auto ro_put = [&](const void* p, usize n) -> u64 {
        u64 addr = ro_seg_addr + ro.size();
        ro.insert(ro.end(), static_cast<const u8*>(p), static_cast<const u8*>(p) + n);
        return addr;
    };

    u64 interp_addr = 0;
    usize interp_off = 0, interp_size = 0;
    if (!is_shared) {
        const char* interp = is_a64 ? "/lib/ld-linux-aarch64.so.1" : "/lib64/ld-linux-x86-64.so.2";
        interp_size = std::strlen(interp) + 1;
        interp_off = ro_seg_off + ro.size();
        interp_addr = ro_put(interp, interp_size);
    }

    ro_align(4);
    const u64 hash_addr = ro_put(hash_tbl.data(), hash_tbl.size() * 4);

    ro_align(8);
    const usize dynsym_ro_idx = ro.size();
    const usize dynsym_off = ro_seg_off + dynsym_ro_idx;
    const u64 dynsym_addr = ro_seg_addr + dynsym_ro_idx;
    const usize dynsym_size = dynsyms.size() * 24;
    ro.resize(ro.size() + dynsym_size, 0);

    const usize dynstr_off = ro_seg_off + ro.size();
    const u64 dynstr_addr = ro_put(dynstr.data(), dynstr.size());

    ro_align(8);
    const usize rela_ro_idx = ro.size();
    const usize rela_off = ro_seg_off + rela_ro_idx;
    const u64 rela_addr = ro_seg_addr + rela_ro_idx;
    const usize rela_size = n_rela * 24;
    ro.resize(ro.size() + rela_size, 0);

    // Strings and read-only globals into ro
    ro_align(8);
    const usize rodata_ro_idx = ro.size();
    const usize rodata_off = ro_seg_off + rodata_ro_idx;
    const u64 rodata_addr = ro_seg_addr + rodata_ro_idx;
    Vec<u64> str_addr(m.strings.size(), 0), glob_addr(m.globals.size(), 0);
    UnorderedMap<StringView, u64> pooled;
    for (usize i = 0; i < m.strings.size(); ++i) {
        if (!str_live[i]) continue;
        auto [it, fresh] = pooled.emplace(StringView(m.strings[i]), ro_seg_addr + ro.size());
        str_addr[i] = it->second;
        if (!fresh) continue;
        ro.insert(ro.end(), m.strings[i].begin(), m.strings[i].end());
        ro.push_back(0);
    }
    for (usize i = 0; i < m.globals.size(); ++i) {
        auto& g = m.globals[i];
        if (g.zero || g.tls || !glob_live[i] || i32(i) == img.tcb || !ro_glob[i]) continue;
        ro_align(g.align);
        glob_addr[i] = ro_put(g.data.data(), g.data.size());
    }
    const usize rodata_size = ro.size() - rodata_ro_idx;

    // Lay out Read-Write PT_LOAD segment (RW):
    // [.init_array (if shared)] [.dynamic] [.got] [.data + TLS + TCB] [.bss]
    const usize rw_seg_off = align_up(ro_seg_off + ro.size(), 16);
    const u64 rw_seg_addr = align_up(ro_seg_addr + ro.size(), page) + (rw_seg_off & (page - 1));
    Vec<u8> data;
    auto rw_align = [&](u64 a) {
        while ((rw_seg_addr + data.size()) % a) data.push_back(0);
    };

    u64 init_array_addr = 0;
    u64 fini_array_addr = 0;
    if (is_shared) {
        rw_align(8);
        init_array_addr = rw_seg_addr + data.size();
        u64 v = text_addr;
        data.insert(data.end(), reinterpret_cast<const u8*>(&v), reinterpret_cast<const u8*>(&v) + 8);
        if (has_fini) {
            fini_array_addr = rw_seg_addr + data.size();
            u64 fv = text_addr + u64(shared_fini->text_pos);
            data.insert(data.end(), reinterpret_cast<const u8*>(&fv), reinterpret_cast<const u8*>(&fv) + 8);
        }
    }

    // Reserve .dynamic entries (we know exact count!)
    Vec<Pair<i64, u64>> dyn_entries;
    for (u32 off : needed_str_off) dyn_entries.push_back({1, off}); // DT_NEEDED
    if (is_shared && soname_str_off) dyn_entries.push_back({14, soname_str_off}); // DT_SONAME
    if (runpath_str_off) dyn_entries.push_back({29, runpath_str_off}); // DT_RUNPATH
    if (is_shared) {
        dyn_entries.push_back({25, init_array_addr}); // DT_INIT_ARRAY
        dyn_entries.push_back({27, 8}); // DT_INIT_ARRAYSZ
        if (has_fini) {
            dyn_entries.push_back({26, fini_array_addr}); // DT_FINI_ARRAY
            dyn_entries.push_back({28, 8}); // DT_FINI_ARRAYSZ
        }
    }
    dyn_entries.push_back({4, hash_addr}); // DT_HASH
    dyn_entries.push_back({5, dynstr_addr}); // DT_STRTAB
    dyn_entries.push_back({6, dynsym_addr}); // DT_SYMTAB
    dyn_entries.push_back({10, dynstr.size()}); // DT_STRSZ
    dyn_entries.push_back({11, 24}); // DT_SYMENT
    if (n_rela > 0) {
        dyn_entries.push_back({7, rela_addr}); // DT_RELA
        dyn_entries.push_back({8, rela_size}); // DT_RELASZ
        dyn_entries.push_back({9, 24}); // DT_RELAENT
    }
    dyn_entries.push_back({30, 8}); // DT_FLAGS = DF_BIND_NOW
    if (is_shared && any_of(m.funcs, [](const Function* f) { return f && f->name.starts_with("__warp_omp_"); }))
        dyn_entries.push_back({0x6ffffffbLL, 0x00000008ULL}); // DT_FLAGS_1 = DF_1_NODELETE (OpenMP persistent pool)
    dyn_entries.push_back({0, 0}); // DT_NULL

    rw_align(8);
    const usize dyn_off = rw_seg_off + data.size();
    const u64 dyn_addr = rw_seg_addr + data.size();
    const usize dyn_size = dyn_entries.size() * 16;
    for (auto [tag, val] : dyn_entries) {
        data.insert(data.end(), reinterpret_cast<const u8*>(&tag), reinterpret_cast<const u8*>(&tag) + 8);
        data.insert(data.end(), reinterpret_cast<const u8*>(&val), reinterpret_cast<const u8*>(&val) + 8);
    }

    // .got slots for external imports
    rw_align(8);
    const u64 got_addr = rw_seg_addr + data.size();
    data.resize(data.size() + imports.size() * 8, 0);

    // Writable globals
    for (usize i = 0; i < m.globals.size(); ++i) {
        auto& g = m.globals[i];
        if (g.zero || g.tls || !glob_live[i] || i32(i) == img.tcb || ro_glob[i]) continue;
        rw_align(g.align);
        glob_addr[i] = rw_seg_addr + data.size();
        data.insert(data.end(), g.data.begin(), g.data.end());
    }

    // TLS + TCB
    u32 tls_align = 64;
    for (usize i = 0; i < m.globals.size(); ++i)
        if (m.globals[i].tls && glob_live[i]) tls_align = max(tls_align, m.globals[i].align);
    rw_align(tls_align);
    u64 tls_start = rw_seg_addr + data.size(), tls_init_start = 0;
    for (bool zero : {true, false})
        for (usize i = 0; i < m.globals.size(); ++i) {
            auto& g = m.globals[i];
            if (!g.tls || !glob_live[i] || g.zero != zero) continue;
            rw_align(g.align);
            glob_addr[i] = rw_seg_addr + data.size();
            if (!zero && !tls_init_start) tls_init_start = glob_addr[i];
            if (g.zero) data.resize(data.size() + g.size, 0);
            else data.insert(data.end(), g.data.begin(), g.data.end());
        }
    rw_align(tls_align);
    u64 tcb_addr = rw_seg_addr + data.size(), tls_size = tcb_addr - tls_start;
    u64 tls_init = tls_init_start ? tcb_addr - tls_init_start : 0;
    glob_addr[img.tcb] = tcb_addr;
    data.resize(data.size() + 64, 0);
    std::memcpy(data.data() + (tcb_addr - rw_seg_addr), &tcb_addr, 8);
    u64 tls_image = rw_seg_addr + data.size() - (tls_size - tls_init);
    data.resize(data.size() + tls_init, 0);

    // BSS
    usize bss = data.size();
    for (int big = 0; big < 2; ++big)
        for (usize i = 0; i < m.globals.size(); ++i) {
            auto& g = m.globals[i];
            if (!g.zero || g.tls || !glob_live[i] || (g.size >= (1u << 20)) != (big == 1)) continue;
            bss = usize(align_up(rw_seg_addr + bss, g.align) - rw_seg_addr);
            glob_addr[i] = rw_seg_addr + bss;
            bss += g.size;
        }

    // Finalize exported data global addresses/sections and write .dynsym into ro
    for (usize k = 0; k < exports.size(); ++k) {
        if (!exports[k].is_data) continue;
        i32 g = exports[k].glob_idx;
        dynsyms[1 + k].value = glob_addr[g];
        dynsyms[1 + k].shndx = u16(m.globals[g].zero ? 7 : ro_glob[g] ? 4 : 6);
    }
    for (usize k = 0; k < dynsyms.size(); ++k) {
        const DynSym& s = dynsyms[k];
        u8* ent = ro.data() + dynsym_ro_idx + k * 24;
        std::memcpy(ent + 0, &s.name_off, 4);
        ent[4] = s.info;
        ent[5] = s.other;
        std::memcpy(ent + 6, &s.shndx, 2);
        std::memcpy(ent + 8, &s.value, 8);
        std::memcpy(ent + 16, &s.size, 8);
    }

    // Fill .rela.dyn entries and patch data pointers
    usize rela_cursor = 0;
    const u64 r_relative = is_a64 ? 1027ULL : 8ULL;  // R_AARCH64_RELATIVE / R_X86_64_RELATIVE
    const u64 r_glob_dat = is_a64 ? 1025ULL : 6ULL;  // R_AARCH64_GLOB_DAT / R_X86_64_GLOB_DAT
    auto emit_rela = [&](u64 offset, u64 info, i64 addend) {
        u8* dst = ro.data() + rela_ro_idx + rela_cursor * 24;
        std::memcpy(dst + 0, &offset, 8);
        std::memcpy(dst + 8, &info, 8);
        std::memcpy(dst + 16, &addend, 8);
        ++rela_cursor;
    };

    if (is_shared) {
        emit_rela(init_array_addr, r_relative, i64(text_addr));
        if (has_fini) emit_rela(fini_array_addr, r_relative, i64(text_addr + u64(shared_fini->text_pos)));
        emit_rela(tcb_addr, r_relative, i64(tcb_addr));
    }

    auto image_at = [&](u64 addr) -> u8* {
        return addr >= rw_seg_addr ? data.data() + (addr - rw_seg_addr) : ro.data() + (addr - ro_seg_addr);
    };
    for (usize i = 0; i < m.globals.size(); ++i) {
        const auto& g = m.globals[i];
        if (g.zero || !glob_live[i]) continue;
        for (const auto& r : g.relocs) {
            u64 v = (r.global_index >= 0 ? glob_addr[r.global_index] : str_addr[r.string_index]) + u64(r.addend);
            u64 at = glob_addr[i] + r.offset;
            std::memcpy(image_at(at), &v, 8);
            if (is_shared) emit_rela(at, r_relative, i64(v));
        }
    }
    if (tls_init) {
        std::memcpy(data.data() + (tcb_addr + 64 - rw_seg_addr), data.data() + (tcb_addr - tls_init - rw_seg_addr),
                    tls_init);
        if (is_shared) {
            for (usize i = 0; i < m.globals.size(); ++i) {
                const auto& g = m.globals[i];
                if (g.zero || !g.tls || !glob_live[i]) continue;
                for (const auto& r : g.relocs) {
                    u64 v = (r.global_index >= 0 ? glob_addr[r.global_index] : str_addr[r.string_index]) + u64(r.addend);
                    u64 at = glob_addr[i] + r.offset + 64 + tls_init;
                    emit_rela(at, r_relative, i64(v));
                }
            }
        }
    }
    for (usize i = 0; i < m.globals.size(); ++i)
        if (glob_live[i] && !m.globals[i].zero && m.globals[i].name == "__ftl_tls_info" && m.globals[i].size == 40) {
            u64 info[5] = {tls_image, tls_size, tcb_addr, tls_align, tls_init};
            std::memcpy(image_at(glob_addr[i]), info, 40);
            if (is_shared) {
                emit_rela(glob_addr[i], r_relative, i64(tls_image));
                emit_rela(glob_addr[i] + 16, r_relative, i64(tcb_addr));
            }
            break;
        }
    for (usize k = 0; k < imports.size(); ++k) {
        u64 sym_idx = first_import_sym + k;
        emit_rela(got_addr + 8 * k, (sym_idx << 32) | r_glob_dat, 0);
    }
    if (rela_cursor != n_rela)
        fatal("internal: dynamic ELF relocation count mismatch (%zu emitted vs %zu reserved)", rela_cursor, n_rela);

    // Build import stubs
    Vec<u8> stubs;
    stubs.reserve(stubs_bytes);
    auto patch_a64_adrp = [](u8* at, u64 pc, u64 target) {
        i64 pages = i64(target >> 12) - i64(pc >> 12);
        u32 w;
        std::memcpy(&w, at, 4);
        w |= u32(pages & 3) << 29 | (u32(pages >> 2) & 0x7ffffu) << 5;
        std::memcpy(at, &w, 4);
    };
    for (usize k = 0; k < imports.size(); ++k) {
        u64 slot = got_addr + 8 * k;
        u64 pc = stubs_addr + k * stub_size;
        if (is_a64) {
            u32 w[3] = {0x90000010u, 0xF9400210u | u32((slot & 0xfffu) >> 3) << 10, 0xD61F0200u};
            patch_a64_adrp(reinterpret_cast<u8*>(w), pc, slot);
            stubs.insert(stubs.end(), reinterpret_cast<const u8*>(w), reinterpret_cast<const u8*>(w) + 12);
        } else {
            // x86-64: jmp qword ptr [rip + disp32]
            i32 disp = i32(i64(slot) - i64(pc + 6));
            u8 ins[6] = {0xff, 0x25, 0, 0, 0, 0};
            std::memcpy(ins + 2, &disp, 4);
            stubs.insert(stubs.end(), ins, ins + 6);
        }
    }

    // Apply code relocations
    auto patch32 = [&](u32 at, u32 v) { std::memcpy(img.code + at, &v, 4); };
    auto patch_or = [&](u32 at, u32 bits) {
        u32 w;
        std::memcpy(&w, img.code + at, 4);
        w |= bits;
        std::memcpy(img.code + at, &w, 4);
    };
    auto patch_i32 = [&](u32 at, i64 v, const char* what) {
        if (v != i32(v)) fatal("{} too large for 32-bit addressing", what);
        patch32(at, u32(v));
    };
    for (const Reloc& r : img.relocs) {
        switch (r.kind) {
            case RelocKind::A64Call26: {
                u64 target = 0;
                if (auto it = import_index.find(r.func); it != import_index.end())
                    target = stubs_addr + it->second * stub_size;
                else if (r.func->text_pos >= 0) target = text_addr + u64(r.func->text_pos);
                else if (r.func->undefined) break;
                else fatal("internal: call to unemitted function '{}'", r.func->name);
                i64 off = i64(target - (text_addr + r.at));
                if (off >= (i64{1} << 27) || off < -(i64{1} << 27)) fatal("text too large for a64 branches");
                patch_or(r.at, u32(off >> 2) & 0x3ffffffu);
                break;
            }
            case RelocKind::CallRel32: {
                u64 target = 0;
                if (auto it = import_index.find(r.func); it != import_index.end())
                    target = stubs_addr + it->second * stub_size;
                else if (r.func->text_pos >= 0) target = text_addr + u64(r.func->text_pos);
                else if (r.func->undefined) break;
                else fatal("internal: call to unemitted function '{}'", r.func->name);
                patch_i32(r.at, i64(target - (text_addr + r.at + 4)), "text");
                break;
            }
            case RelocKind::CallRel32Off:
                patch_i32(r.at, r.func->text_pos + r.addend - i64(r.at + 4), "text");
                break;
            case RelocKind::A64MovAbs32:
            case RelocKind::A64MovTpOff32: {
                if (is_shared && r.kind == RelocKind::A64MovAbs32)
                    fatal("internal: non-PIC relocation (A64MovAbs32) in shared library");
                u64 addr = (r.is_string ? str_addr[r.index] : glob_addr[r.index]) + u64(r.addend);
                u32 v = r.kind == RelocKind::A64MovTpOff32 ? u32(addr - tcb_addr) : u32(addr);
                patch_or(r.at, (v & 0xffffu) << 5);
                patch_or(r.at + 4, (v >> 16) << 5);
                break;
            }
            case RelocKind::A64Adr21:
            case RelocKind::A64Literal19: {
                u64 addr = (r.is_string ? str_addr[r.index] : glob_addr[r.index]) + u64(r.addend);
                i64 off = i64(addr) - i64(text_addr + r.at);
                if (off >= (i64{1} << 20) || off < -(i64{1} << 20)) fatal("internal: data too far for adr");
                if (r.kind == RelocKind::A64Literal19 && (off & 3)) fatal("internal: a misaligned literal");
                patch_or(r.at, u32(off & 3) << 29 | (u32(off >> 2) & 0x7FFFFu) << 5);
                break;
            }
            case RelocKind::A64AdrPage21:
            case RelocKind::A64Lo12: {
                u64 addr = (r.is_string ? str_addr[r.index] : glob_addr[r.index]) + u64(r.addend);
                if (r.kind == RelocKind::A64AdrPage21) {
                    i64 pages = i64(addr >> 12) - i64((text_addr + r.at) >> 12);
                    if (pages >= i64{1} << 20 || pages < -(i64{1} << 20)) fatal("data segment too far for adrp");
                    patch_or(r.at, u32(pages & 3) << 29 | (u32(pages >> 2) & 0x7ffffu) << 5);
                    break;
                }
                u32 w;
                std::memcpy(&w, img.code + r.at, 4);
                u32 scale = a64_lo12_scale(w);
                if (addr & ((1u << scale) - 1)) fatal("internal: a misaligned low-12 relocation");
                patch_or(r.at, u32((addr & 0xfffu) >> scale) << 10);
                break;
            }
            case RelocKind::FuncAbs32:
            case RelocKind::TableAbs32: {
                if (is_shared)
                    fatal("internal: non-PIC function table relocation (kind %d) in shared library", int(r.kind));
                i64 pos = r.kind == RelocKind::FuncAbs32 ? r.func->text_pos : r.func->table_pos;
                if (pos < 0) fatal("internal: table entry of unemitted function '{}'", r.func->name);
                patch_i32(r.at, i64(text_addr + u64(pos)), "text");
                break;
            }
            case RelocKind::Abs32Code:
                if (is_shared) fatal("internal: non-PIC Abs32Code relocation in shared library");
                patch_i32(r.at, i64(text_addr + u64(r.addend)), "text");
                break;
            case RelocKind::TpOff32:
            case RelocKind::Rel32:
            case RelocKind::Abs32: {
                if (is_shared && r.kind == RelocKind::Abs32)
                    fatal("internal: non-PIC Abs32 relocation in shared library");
                u64 addr = (r.is_string ? str_addr[r.index] : glob_addr[r.index]) + u64(r.addend);
                if (r.kind == RelocKind::Rel32) {
                    i64 rel = i64(addr - (text_addr + r.at + 4));
                    patch_i32(r.at, rel, "static data");
                    break;
                }
                if (r.kind == RelocKind::TpOff32) {
                    patch_i32(r.at, i64(addr - tcb_addr), "thread-local data");
                    break;
                }
                patch32(r.at, u32(addr));
                break;
            }
            case RelocKind::A64TpSub12: {
                u64 below = tcb_addr - glob_addr[r.index];
                u32 w, before;
                std::memcpy(&w, img.code + r.at, 4);
                std::memcpy(&before, img.code + r.at - 4, 4);
                bool high = w >> 22 & 1;
                if (below >> (high || before >> 22 == 0xD1400000u >> 22 ? 24 : 12))
                    fatal("internal: thread-local data out of range");
                if (u32 nop = 0xD503201Fu; high && below < 4096) std::memcpy(img.code + r.at, &nop, 4);
                else patch_or(r.at, u32(high ? below >> 12 : below & 0xFFF) << 10);
                break;
            }
            case RelocKind::ImageOff32:
                patch_i32(r.at, i64((r.is_string ? str_addr[r.index] : glob_addr[r.index]) + u64(r.addend) - image_base),
                          "static data");
                break;
            case RelocKind::FuncTable64: {
                if (r.func->text_pos < 0) fatal("internal: table entry of unemitted function '{}'", r.func->name);
                i64 v = r.func->text_pos - r.addend;
                std::memcpy(img.code + r.at, &v, 8);
                break;
            }
            case RelocKind::TableRel32:
                patch_i32(r.at, r.func->table_pos - i64(r.at + 4), "text");
                break;
            case RelocKind::ImageMark:
                if (r.index != i32(ImageMark::Base))
                    fatal("internal: static-pie ImageMark relocation in dynamic ELF");
                if (is_a64) {
                    patch_a64_adrp(img.code + r.at, text_addr + r.at, image_base);
                    patch_or(r.at + 4, u32(image_base & 0xfffu) << 10);
                } else {
                    patch_i32(r.at, i64(image_base) - i64(text_addr + r.at + 4), "image");
                }
                break;
        }
    }

    // Build ELF header + Program Headers
    Vec<u8> head(text_off, 0);
    auto put = [&](usize at, auto... v) { ((std::memcpy(&head[at], &v, sizeof v), at += sizeof v), ...); };
    const u8 ident[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0};
    std::memcpy(head.data(), ident, 16);
    const u16 e_type = is_shared ? 3 : 2; // ET_DYN vs ET_EXEC
    const u64 e_entry = is_shared ? 0 : text_addr;
    put(16, e_type, u16{arch_info.elf_machine}, u32{1}, e_entry, u64{64});
    put(52, u16{64}, u16{56}, n_phdrs);

    constexpr u32 pt_load = 1, pt_dynamic = 2, pt_interp = 3, pt_phdr = 6, pt_gnu_stack = 0x6474e551;
    constexpr u32 pf_x = 1, pf_w = 2, pf_r = 4;
    usize ph = 64;
    auto segment = [&](u32 type, u32 flags, u64 off, u64 addr, u64 file_size, u64 mem_size, u64 align) {
        put(ph, type, flags, off, addr, addr, file_size, mem_size, align);
        ph += 56;
    };
    if (!is_shared) {
        segment(pt_phdr, pf_r, 64, image_base + 64, u64(n_phdrs) * 56, u64(n_phdrs) * 56, 8);
        segment(pt_interp, pf_r, interp_off, interp_addr, interp_size, interp_size, 1);
    }
    segment(pt_load, pf_r | pf_x, 0, image_base, rx_end, rx_end, page);
    segment(pt_load, pf_r, ro_seg_off, ro_seg_addr, ro.size(), ro.size(), page);
    segment(pt_load, pf_r | pf_w, rw_seg_off, rw_seg_addr, data.size(), max<usize>(bss, 1), page);
    segment(pt_dynamic, pf_r | pf_w, dyn_off, dyn_addr, dyn_size, dyn_size, 8);
    segment(pt_gnu_stack, pf_r | pf_w, 0, 0, 0, 0, 16);

    // Emit clean section headers (.text, .dynsym, .dynstr, .rodata, .dynamic, .data, .bss, .rela.dyn, .shstrtab)
    Vec<u8> tail;
    const usize tail_base = rw_seg_off + data.size();
    String shstr(1, '\0');
    auto add_sh = [&](const char* s) -> u32 {
        u32 at = u32(shstr.size());
        shstr += s;
        shstr.push_back('\0');
        return at;
    };
    u32 n_text = add_sh(".text"), n_dynsym = add_sh(".dynsym"), n_dynstr = add_sh(".dynstr"),
        n_rodata = add_sh(".rodata"), n_dynamic = add_sh(".dynamic"), n_data = add_sh(".data"),
        n_bss = add_sh(".bss"), n_rela_sh = add_sh(".rela.dyn"), n_shstrtab = add_sh(".shstrtab");
    usize shstr_off = tail_base + tail.size();
    tail.insert(tail.end(), shstr.begin(), shstr.end());
    while ((tail_base + tail.size()) % 8) tail.push_back(0);
    usize sh_off = tail_base + tail.size();
    auto put_sh = [&](u32 name, u32 type, u64 flags, u64 addr, u64 off, u64 size, u32 link, u32 info, u64 align,
                      u64 entsize) {
        auto push_v = [&](auto v) {
            tail.insert(tail.end(), reinterpret_cast<const u8*>(&v), reinterpret_cast<const u8*>(&v) + sizeof v);
        };
        push_v(name); push_v(type); push_v(flags); push_v(addr); push_v(off);
        push_v(size); push_v(link); push_v(info); push_v(align); push_v(entsize);
    };
    put_sh(0, 0, 0, 0, 0, 0, 0, 0, 0, 0); // 0: NULL
    put_sh(n_text, 1, 6, text_addr, text_off, img.code_size, 0, 0, text_align, 0); // 1: .text
    put_sh(n_dynsym, 11, 2, dynsym_addr, dynsym_off, dynsym_size, 3, 1, 8, 24); // 2: .dynsym (link=3 .dynstr)
    put_sh(n_dynstr, 3, 2, dynstr_addr, dynstr_off, dynstr.size(), 0, 0, 1, 0); // 3: .dynstr
    put_sh(n_rodata, 1, 2, rodata_addr, rodata_off, rodata_size, 0, 0, 8, 0); // 4: .rodata
    put_sh(n_dynamic, 6, 3, dyn_addr, dyn_off, dyn_size, 3, 0, 8, 16); // 5: .dynamic (link=3 .dynstr)
    put_sh(n_data, 1, 3, rw_seg_addr, rw_seg_off, data.size(), 0, 0, 8, 0); // 6: .data
    put_sh(n_bss, 8, 3, rw_seg_addr + data.size(), rw_seg_off + data.size(), bss - data.size(), 0, 0, 8, 0); // 7: .bss
    put_sh(n_rela_sh, 4, 2, rela_addr, rela_off, rela_size, 2, 0, 8, 24); // 8: .rela.dyn (link=2 .dynsym)
    put_sh(n_shstrtab, 3, 0, 0, shstr_off, shstr.size(), 0, 0, 1, 0); // 9: .shstrtab
    put(40, u64{sh_off});
    put(58, u16{64}, u16{10}, u16{9});

    const u8 pad[16] = {};
    auto bytes = [](const void* p, usize n) { return StringView(static_cast<const char*>(p), n); };
    write_output_file(path,
                      {bytes(head.data(), head.size()), bytes(img.code, img.code_size),
                       bytes(pad, stubs_off - (text_off + img.code_size)), bytes(stubs.data(), stubs.size()),
                       bytes(pad, ro_seg_off - rx_end), bytes(ro.data(), ro.size()),
                       bytes(pad, rw_seg_off - (ro_seg_off + ro.size())), bytes(data.data(), data.size()),
                       bytes(tail.data(), tail.size())},
                      true);
}

} // namespace dyn_elf

} // namespace Ftl::Backend
