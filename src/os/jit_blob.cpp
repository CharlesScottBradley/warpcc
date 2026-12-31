// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Additive WJIT0002 relocatable JIT blob emitter consuming Ftl::Backend::LinkImage.

#include "backend/backend.h"
#include "os/jit_blob.h"

#include <cerrno>
#include <cstring>
#include <unistd.h>

namespace Ftl::Backend {

namespace {

using namespace warpcc_wjit;

inline u64 wjit_align_up(u64 v, u64 a) {
    if (a <= 1) return v;
    return (v + a - 1) & ~(a - 1);
}

inline void wjit_patch_or32(Vec<u8>& code, u32 at, u32 bits) {
    u32 w = 0;
    std::memcpy(&w, code.data() + at, 4);
    w |= bits;
    std::memcpy(code.data() + at, &w, 4);
}

inline void wjit_patch_u32(Vec<u8>& code, u32 at, u32 v) {
    std::memcpy(code.data() + at, &v, 4);
}

inline void wjit_patch_i32(Vec<u8>& code, u32 at, i64 v, const char* what) {
    if (v != i32(v)) fatal("jit-blob: {} offset out of 32-bit range", what);
    u32 u = u32(i32(v));
    std::memcpy(code.data() + at, &u, 4);
}

inline void wjit_write_all_fd(int fd, const u8* p, usize n) {
    usize off = 0;
    while (off < n) {
        ssize_t w = ::write(fd, p + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            fatal("jit-blob: failed writing to output fd: {}", std::strerror(errno));
        }
        off += usize(w);
    }
}

} // namespace

void write_jit_blob(const char* path, LinkImage& img, IR::Module& m) {
    using namespace IR;
    using namespace warpcc_wjit;

    const bool is_a64 = arch_info.arch == Arch::A64;
    const u16 w_arch = is_a64 ? WJIT_ARCH_A64 : WJIT_ARCH_X64;
    const u16 w_os = target_os_macos ? WJIT_OS_MACOS : WJIT_OS_LINUX;

    // 1. Collect live globals/strings and external host imports (with origin tags)
    Vec<u8> glob_live(m.globals.size(), 0), str_live(m.strings.size(), 0);
    Vec<i32> work;
    auto mark_live = [&](bool is_string, i32 idx) {
        if (idx < 0) return;
        if (is_string) {
            str_live[usize(idx)] = 1;
        } else if (!glob_live[usize(idx)]) {
            glob_live[usize(idx)] = 1;
            work.push_back(idx);
        }
    };

    struct RawImp {
        String name;
        u32 flags;
    };
    Vec<RawImp> import_recs;
    UnorderedMap<const Function*, u32> import_index;

    for (const Reloc& r : img.relocs) {
        if (r.kind == RelocKind::A64Call26 || r.kind == RelocKind::CallRel32) {
            if (r.func && r.func->text_pos < 0) {
                auto it = m.host_imports.find(r.func);
                bool is_rt_prefix = target_host_function(r.func->name);
                bool is_host = it != m.host_imports.end() || is_rt_prefix;
                if (is_host && import_index.try_emplace(r.func, u32(import_recs.size())).second) {
                    String sym;
                    u32 flags = WJIT_IMP_USER_HOST;
                    if (it != m.host_imports.end()) {
                        sym = it->second.second;
                        if (it->second.first == "__warpcc_rt" || is_rt_prefix) {
                            flags = WJIT_IMP_RUNTIME_OS;
                        }
                    } else {
                        sym = r.func->name.substr(target_host_prefixes[0].prefix.size());
                        flags = WJIT_IMP_RUNTIME_OS;
                    }
                    import_recs.push_back({std::move(sym), flags});
                }
            }
            continue;
        }
        if (r.kind == RelocKind::Abs32 || r.kind == RelocKind::Rel32 || r.kind == RelocKind::TpOff32
            || r.kind == RelocKind::A64MovAbs32 || r.kind == RelocKind::A64MovTpOff32
            || r.kind == RelocKind::A64AdrPage21 || r.kind == RelocKind::A64Lo12
            || r.kind == RelocKind::ImageOff32 || r.kind == RelocKind::A64TpSub12) {
            mark_live(r.is_string, r.index);
        }
    }
    for (const auto& [g, _] : m.host_data_exports)
        if (g >= 0 && usize(g) < m.globals.size() && !m.globals[usize(g)].tls) mark_live(false, g);
    if (img.tcb >= 0 && usize(img.tcb) < m.globals.size()) mark_live(false, img.tcb);
    for (usize i = 0; i < m.globals.size(); ++i) {
        if (!m.globals[i].tls && m.globals[i].name == "__ftl_wjit_mod_id") mark_live(false, i32(i));
    }
    while (!work.empty()) {
        i32 g = take_back(work);
        for (const auto& r : m.globals[usize(g)].relocs) {
            if (r.global_index >= 0) mark_live(false, r.global_index);
            else if (r.string_index >= 0) mark_live(true, r.string_index);
        }
    }

    // 2. Partition globals between pure-RO (zero relocs -> WJIT_SEG_RODATA) and RW (WJIT_SEG_RW)
    Vec<u8> is_ro(m.globals.size(), 0);
    for (usize i = 0; i < m.globals.size(); ++i) {
        const auto& g = m.globals[i];
        if (g.readonly && !g.zero && !g.tls && g.relocs.empty()) is_ro[i] = 1;
    }
    for (i32 g : m.const_pool) {
        if (g >= 0 && usize(g) < m.globals.size() && m.globals[usize(g)].relocs.empty()) is_ro[usize(g)] = 1;
    }

    // Layout RODATA (strings + pure-RO globals)
    Vec<u8> rodata;
    u32 rodata_align = 16;
    Vec<u32> str_off(m.strings.size(), 0);
    Vec<u32> glob_off(m.globals.size(), 0);
    Vec<u8> glob_seg(m.globals.size(), WJIT_SEG_RW);

    UnorderedMap<StringView, u32> pooled_str;
    for (usize i = 0; i < m.strings.size(); ++i) {
        if (!str_live[i]) continue;
        auto [it, fresh] = pooled_str.emplace(StringView(m.strings[i]), u32(rodata.size()));
        str_off[i] = it->second;
        if (fresh) {
            rodata.insert(rodata.end(), m.strings[i].begin(), m.strings[i].end());
            rodata.push_back(0);
        }
    }
    for (usize i = 0; i < m.globals.size(); ++i) {
        const auto& g = m.globals[i];
        if (g.zero || g.tls || !glob_live[i] || i32(i) == img.tcb || !is_ro[i]) continue;
        u32 al = g.align ? g.align : 1u;
        if (al > 65536u) fatal("jit-blob: rodata global '{}' alignment {} exceeds 65536", g.name, al);
        if (al > rodata_align) rodata_align = al;
        rodata.resize(wjit_align_up(rodata.size(), al), 0);
        glob_seg[i] = WJIT_SEG_RODATA;
        glob_off[i] = u32(rodata.size());
        rodata.insert(rodata.end(), g.data.begin(), g.data.end());
    }

    // Layout RW DATA (initialized RW globals + TLS + __ftl_tcb + tls_init copy) + BSS
    Vec<u8> rwdata;
    u32 rw_align = 16;
    auto align_rw = [&](u32 al) {
        if (al > 65536u) fatal("jit-blob: rw global alignment {} exceeds 65536", al);
        if (al > rw_align) rw_align = al;
        if (al > 1) rwdata.resize(wjit_align_up(rwdata.size(), al), 0);
    };
    for (usize i = 0; i < m.globals.size(); ++i) {
        const auto& g = m.globals[i];
        if (g.zero || g.tls || !glob_live[i] || i32(i) == img.tcb || is_ro[i]) continue;
        align_rw(g.align);
        glob_seg[i] = WJIT_SEG_RW;
        glob_off[i] = u32(rwdata.size());
        rwdata.insert(rwdata.end(), g.data.begin(), g.data.end());
    }

    u32 tls_align = 64;
    for (usize i = 0; i < m.globals.size(); ++i) {
        if (m.globals[i].tls && glob_live[i]) {
            if (m.globals[i].align > 4096)
                fatal("jit-blob: thread-local '{}' alignment {} exceeds 4096", m.globals[i].name, m.globals[i].align);
            if (m.globals[i].align > tls_align) tls_align = m.globals[i].align;
        }
    }
    align_rw(tls_align);
    u32 tls_start = u32(rwdata.size());
    u32 tls_init_start = 0;
    bool has_tls_init = false;
    for (bool zero : {true, false}) {
        for (usize i = 0; i < m.globals.size(); ++i) {
            const auto& g = m.globals[i];
            if (!g.tls || !glob_live[i] || g.zero != zero) continue;
            align_rw(g.align);
            glob_seg[i] = WJIT_SEG_RW;
            glob_off[i] = u32(rwdata.size());
            if (!zero && !has_tls_init) {
                tls_init_start = glob_off[i];
                has_tls_init = true;
            }
            if (zero) rwdata.resize(rwdata.size() + g.size, 0);
            else rwdata.insert(rwdata.end(), g.data.begin(), g.data.end());
        }
    }
    align_rw(tls_align);
    u32 tcb_off = u32(rwdata.size());
    u32 tls_size = tcb_off - tls_start;
    u32 tls_init = has_tls_init ? (tcb_off - tls_init_start) : 0;
    if (img.tcb >= 0 && usize(img.tcb) < m.globals.size()) {
        glob_seg[usize(img.tcb)] = WJIT_SEG_RW;
        glob_off[usize(img.tcb)] = tcb_off;
    }
    rwdata.resize(rwdata.size() + 64 + tls_init, 0);
    if (tls_init > 0) {
        std::memcpy(rwdata.data() + tcb_off + 64, rwdata.data() + tls_init_start, tls_init);
    }
    u32 tls_image_off = tcb_off + 64 - (tls_size - tls_init);

    u32 data_size = u32(rwdata.size());
    u64 bss_cursor = data_size;
    for (bool big : {false, true}) {
        for (usize i = 0; i < m.globals.size(); ++i) {
            const auto& g = m.globals[i];
            if (!g.zero || g.tls || !glob_live[i] || (g.size >= (1u << 20)) != big) continue;
            u32 al = g.align ? g.align : 1u;
            if (al > 65536u) fatal("jit-blob: bss global '{}' alignment {} exceeds 65536", g.name, al);
            if (al > rw_align) rw_align = al;
            bss_cursor = wjit_align_up(bss_cursor, al);
            glob_seg[i] = WJIT_SEG_RW;
            glob_off[i] = u32(bss_cursor);
            bss_cursor += g.size;
        }
    }
    if (bss_cursor > 0x7FFFFFFFULL) fatal("jit-blob: RW segment exceeds 2 GiB");
    u32 bss_size = u32(bss_cursor - data_size);

    // Record __ftl_wjit_mod_id offset so libwarpcc stamps a unique monotonic module ID at load time
    u32 mod_id_off = kNoOffset;
    for (usize i = 0; i < m.globals.size(); ++i) {
        if (glob_live[i] && !m.globals[i].tls && m.globals[i].name == "__ftl_wjit_mod_id" && m.globals[i].size >= 8) {
            mod_id_off = glob_off[i];
            break;
        }
    }

    // Record __ftl_wjit_fini offset so libwarpcc runs C++ static destructors & atexit handlers on unload
    u32 fini_off = kNoOffset;
    if (const Function* ff = find_function(m, "__ftl_wjit_fini"); ff && ff->text_pos >= 0) {
        fini_off = u32(ff->text_pos);
    }

    // 3. Record 64-bit internal pointer fixups in RW data
    Vec<WjitDataReloc> data_relocs;
    // TCB self-pointer at tcb_off -> RW:tcb_off
    data_relocs.push_back({tcb_off, WJIT_SEG_RW, u64(tcb_off)});
    for (usize i = 0; i < m.globals.size(); ++i) {
        const auto& g = m.globals[i];
        if (g.zero || !glob_live[i]) continue;
        for (const auto& r : g.relocs) {
            u8 tseg = r.global_index >= 0 ? glob_seg[usize(r.global_index)] : WJIT_SEG_RODATA;
            u64 toff = u64(r.global_index >= 0 ? glob_off[usize(r.global_index)] : str_off[usize(r.string_index)])
                + u64(r.addend);
            data_relocs.push_back({glob_off[i] + r.offset, u32(tseg), toff});
            if (g.tls) {
                data_relocs.push_back({glob_off[i] + r.offset + 64 + tls_init, u32(tseg), toff});
            }
        }
        if (g.name == "__ftl_tls_info" && g.size == 40) {
            u64 info[5] = {0, u64(tls_size), 0, u64(tls_align), u64(tls_init)};
            std::memcpy(rwdata.data() + glob_off[i], info, 40);
            data_relocs.push_back({glob_off[i] + 0, WJIT_SEG_RW, u64(tls_image_off)});
            data_relocs.push_back({glob_off[i] + 16, WJIT_SEG_RW, u64(tcb_off)});
        }
    }

    // 4. Patch position-independent code relocations and record load-time code relocations
    Vec<u8> code_buf(img.code, img.code + img.code_size);
    Vec<WjitCodeReloc> code_relocs;

    for (const Reloc& r : img.relocs) {
        switch (r.kind) {
            case RelocKind::A64Call26: {
                auto it = import_index.find(r.func);
                if (it != import_index.end()) {
                    code_relocs.push_back({r.at, it->second, 0, WJIT_RELOC_A64_CALL26, WJIT_SEG_IMPORT, 0, 0});
                } else if (r.func && r.func->text_pos >= 0) {
                    i64 off = i64(r.func->text_pos) - i64(r.at);
                    if (off >= (i64{1} << 27) || off < -(i64{1} << 27)) fatal("jit-blob: a64 branch out of range");
                    wjit_patch_or32(code_buf, r.at, u32(off >> 2) & 0x3FFFFFFu);
                } else if (r.func && r.func->undefined) {
                    break;
                } else {
                    fatal("jit-blob: call to unemitted function '{}'", r.func ? r.func->name : "<null>");
                }
                break;
            }
            case RelocKind::CallRel32: {
                auto it = import_index.find(r.func);
                if (it != import_index.end()) {
                    code_relocs.push_back({r.at, it->second, 0, WJIT_RELOC_X64_CALL_REL32, WJIT_SEG_IMPORT, 0, 0});
                } else if (r.func && r.func->text_pos >= 0) {
                    wjit_patch_i32(code_buf, r.at, i64(r.func->text_pos) - i64(r.at + 4), "text");
                } else if (r.func && r.func->undefined) {
                    break;
                } else {
                    fatal("jit-blob: call to unemitted function '{}'", r.func ? r.func->name : "<null>");
                }
                break;
            }
            case RelocKind::CallRel32Off:
                wjit_patch_i32(code_buf, r.at, i64(r.func->text_pos) + r.addend - i64(r.at + 4), "text");
                break;
            case RelocKind::A64MovTpOff32: {
                u64 addr = u64(glob_off[usize(r.index)]) + u64(r.addend);
                u32 v = u32(addr - u64(tcb_off));
                wjit_patch_or32(code_buf, r.at, (v & 0xFFFFu) << 5);
                wjit_patch_or32(code_buf, r.at + 4, (v >> 16) << 5);
                break;
            }
            case RelocKind::A64TpSub12: {
                u64 below = u64(tcb_off) - u64(glob_off[usize(r.index)]);
                u32 w = 0, before = 0;
                std::memcpy(&w, code_buf.data() + r.at, 4);
                std::memcpy(&before, code_buf.data() + r.at - 4, 4);
                bool high = (w >> 22) & 1u;
                if (below >> (high || (before >> 22) == (0xD1400000u >> 22) ? 24 : 12))
                    fatal("jit-blob: thread-local data out of range");
                if (u32 nop = 0xD503201Fu; high && below < 4096) wjit_patch_u32(code_buf, r.at, nop);
                else wjit_patch_or32(code_buf, r.at, u32(high ? (below >> 12) : (below & 0xFFFu)) << 10);
                break;
            }
            case RelocKind::TpOff32: {
                u64 addr = u64(glob_off[usize(r.index)]) + u64(r.addend);
                wjit_patch_i32(code_buf, r.at, i64(addr) - i64(tcb_off), "tls");
                break;
            }
            case RelocKind::A64AdrPage21: {
                u8 seg = r.is_string ? WJIT_SEG_RODATA : glob_seg[usize(r.index)];
                u32 off = r.is_string ? str_off[usize(r.index)] : glob_off[usize(r.index)];
                code_relocs.push_back({r.at, off, r.addend, WJIT_RELOC_A64_ADR_PAGE21, seg, 0, 0});
                break;
            }
            case RelocKind::A64Lo12: {
                u8 seg = r.is_string ? WJIT_SEG_RODATA : glob_seg[usize(r.index)];
                u32 off = r.is_string ? str_off[usize(r.index)] : glob_off[usize(r.index)];
                code_relocs.push_back({r.at, off, r.addend, WJIT_RELOC_A64_LO12, seg, 0, 0});
                break;
            }
            case RelocKind::Rel32: {
                u8 seg = r.is_string ? WJIT_SEG_RODATA : glob_seg[usize(r.index)];
                u32 off = r.is_string ? str_off[usize(r.index)] : glob_off[usize(r.index)];
                code_relocs.push_back({r.at, off, r.addend, WJIT_RELOC_X64_REL32, seg, 0, 0});
                break;
            }
            case RelocKind::ImageOff32: {
                u8 seg = r.is_string ? WJIT_SEG_RODATA : glob_seg[usize(r.index)];
                u32 off = r.is_string ? str_off[usize(r.index)] : glob_off[usize(r.index)];
                code_relocs.push_back({r.at, off, r.addend, WJIT_RELOC_X64_IMAGE_OFF32, seg, 0, 0});
                break;
            }
            case RelocKind::ImageMark: {
                if (r.index != i32(ImageMark::Base))
                    fatal("jit-blob: ImageMark kind {} unsupported in WJIT", r.index);
                if constexpr (arch_info.arch == Arch::A64) {
                    code_relocs.push_back({r.at, 0, 0, WJIT_RELOC_A64_ADR_PAGE21, WJIT_SEG_CODE, 0, 0});
                    code_relocs.push_back({r.at + 4, 0, 0, WJIT_RELOC_A64_LO12, WJIT_SEG_CODE, 0, 0});
                } else {
                    code_relocs.push_back({r.at, 0, 0, WJIT_RELOC_X64_REL32, WJIT_SEG_CODE, 0, 0});
                }
                break;
            }
            case RelocKind::A64Adr21:
            case RelocKind::A64Literal19:
            case RelocKind::TableRel32:
            case RelocKind::FuncTable64:
            case RelocKind::A64MovAbs32:
            case RelocKind::Abs32:
            case RelocKind::Abs32Code:
            case RelocKind::FuncAbs32:
            case RelocKind::TableAbs32:
                fatal("jit-blob: non-PIC relocation kind {} unsupported in WJIT", int(r.kind));
        }
    }

    // 5. Build strtab + import/export tables
    String strtab(1, '\0');
    auto add_str = [&](StringView s) -> u32 {
        u32 at = u32(strtab.size());
        strtab.append(s.data(), s.size());
        strtab.push_back('\0');
        return at;
    };

    Vec<WjitImport> w_imports;
    w_imports.reserve(import_recs.size());
    for (const RawImp& imp : import_recs) w_imports.push_back({add_str(imp.name), imp.flags});

    struct RawExp {
        String name;
        u32 seg;
        u32 off;
        u32 is_data;
    };
    Vec<RawExp> raw_exports;
    for (const auto& [f, name] : m.host_exports) {
        if (f && f->text_pos >= 0) raw_exports.push_back({name, WJIT_SEG_CODE, u32(f->text_pos), 0});
    }
    for (const auto& [g_idx, name] : m.host_data_exports) {
        if (g_idx >= 0 && usize(g_idx) < m.globals.size() && glob_live[usize(g_idx)] && !m.globals[usize(g_idx)].tls) {
            raw_exports.push_back({name, u32(glob_seg[usize(g_idx)]), glob_off[usize(g_idx)], 1});
        }
    }
    sort(raw_exports, [](const RawExp& a, const RawExp& b) { return a.name < b.name; });
    raw_exports.erase(std::unique(raw_exports.begin(), raw_exports.end(),
                                  [](const RawExp& a, const RawExp& b) { return a.name == b.name; }),
                      raw_exports.end());

    Vec<WjitExport> w_exports;
    w_exports.reserve(raw_exports.size());
    for (const RawExp& e : raw_exports) w_exports.push_back({add_str(e.name), e.seg, e.off, e.is_data});

    // 6. Serialize flat WJIT0002 bundle
    WjitHeader hdr{};
    hdr.magic = kWjitMagic;
    hdr.arch = w_arch;
    hdr.os = w_os;
    hdr.flags = WJIT_FLAG_HAS_INIT
        | (fini_off != kNoOffset ? WJIT_FLAG_HAS_FINI : 0u)
        | (mod_id_off != kNoOffset ? WJIT_FLAG_HAS_MOD_ID : 0u)
        | (arch_info.arch == Arch::A64 && a64_lse ? WJIT_FLAG_A64_LSE : 0u);
    hdr.code_size = u32(code_buf.size());
    hdr.code_align = img.code_align ? img.code_align : 16u;
    hdr.rodata_size = u32(rodata.size());
    hdr.rodata_align = rodata_align;
    hdr.data_size = data_size;
    hdr.bss_size = bss_size;
    hdr.rw_align = rw_align;
    hdr.init_offset = 0; // shared-mode initializer sits at code offset 0
    hdr.fini_offset = fini_off;
    hdr.mod_id_offset = mod_id_off;
    hdr.n_imports = u32(w_imports.size());
    hdr.n_exports = u32(w_exports.size());
    hdr.n_code_relocs = u32(code_relocs.size());
    hdr.n_data_relocs = u32(data_relocs.size());
    hdr.strtab_size = u32(strtab.size());
    hdr.reserved0 = 0;

    Vec<u8> out;
    out.reserve(sizeof(hdr) + code_buf.size() + rodata.size() + rwdata.size()
                + w_imports.size() * sizeof(WjitImport) + w_exports.size() * sizeof(WjitExport)
                + code_relocs.size() * sizeof(WjitCodeReloc) + data_relocs.size() * sizeof(WjitDataReloc)
                + strtab.size());
    auto append_bytes = [&](const void* p, usize n) {
        if (!n) return;
        const auto* b = static_cast<const u8*>(p);
        out.insert(out.end(), b, b + n);
    };
    append_bytes(&hdr, sizeof(hdr));
    append_bytes(code_buf.data(), code_buf.size());
    append_bytes(rodata.data(), rodata.size());
    append_bytes(rwdata.data(), rwdata.size());
    append_bytes(w_imports.data(), w_imports.size() * sizeof(WjitImport));
    append_bytes(w_exports.data(), w_exports.size() * sizeof(WjitExport));
    append_bytes(code_relocs.data(), code_relocs.size() * sizeof(WjitCodeReloc));
    append_bytes(data_relocs.data(), data_relocs.size() * sizeof(WjitDataReloc));
    append_bytes(strtab.data(), strtab.size());

    if (jit_blob_out_fd >= 0) {
        wjit_write_all_fd(jit_blob_out_fd, out.data(), out.size());
    } else {
        String s(reinterpret_cast<const char*>(out.data()), out.size());
        write_output_file(path, {s}, false);
    }
}

} // namespace Ftl::Backend
