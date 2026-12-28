// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Modular external shared-library (.dylib, .tbd, .so) symbol loader for warpcc/FTLC.

#pragma once

#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>

#include "support/containers.h"

namespace Ftl::DynImport {

struct DynLib {
    String path;
    String install_name;
    Vec<String> symbols;
};

namespace detail {

inline bool file_ok(const String& p) {
    struct stat st{};
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

inline String sdk_root_from_path(StringView p) {
    for (StringView mark : {"/usr/lib/", "/System/Library/"}) {
        if (usize at = p.find(mark); at != StringView::npos && at > 0) return String(p.substr(0, at));
    }
    return {};
}

inline String resolve_tbd_reexport(const String& cur_path, StringView lib_path) {
    String sdk = sdk_root_from_path(cur_path);
    auto try_tbd = [&](String cand) -> String {
        if (file_ok(cand)) return cand;
        return {};
    };
    Vec<String> bases;
    if (!sdk.empty() && lib_path.starts_with("/")) bases.push_back(sdk + String(lib_path));
    bases.push_back(String(lib_path));
    for (const String& base : bases) {
        if (base.ends_with(".dylib")) {
            String stem = base.substr(0, base.size() - 6);
            if (String r = try_tbd(stem + ".tbd"); !r.empty()) return r;
            // Strip version suffix like libcharset.1 -> libcharset.tbd
            usize sl = stem.rfind('/'), dot = stem.rfind('.');
            if (dot != String::npos && (sl == String::npos || dot > sl))
                if (String r = try_tbd(stem.substr(0, dot) + ".tbd"); !r.empty()) return r;
        }
        if (String r = try_tbd(base + ".tbd"); !r.empty()) return r;
        // Framework install-name: .../Foo.framework/Versions/A/Foo -> .../Foo.framework/Foo.tbd
        if (usize fw = base.find(".framework/"); fw != String::npos) {
            usize sl = base.rfind('/');
            StringView name = sl == String::npos ? StringView(base) : StringView(base).substr(sl + 1);
            String cand = base.substr(0, fw + 11) + String(name) + ".tbd";
            if (String r = try_tbd(cand); !r.empty()) return r;
        }
    }
    return {};
}

inline u16 rd16le(const u8* p) {
    u16 v;
    std::memcpy(&v, p, 2);
    return v;
}
inline u32 rd32le(const u8* p) {
    u32 v;
    std::memcpy(&v, p, 4);
    return v;
}
inline u64 rd64le(const u8* p) {
    u64 v;
    std::memcpy(&v, p, 8);
    return v;
}
inline u32 rd32be(const u8* p) { return std::byteswap(rd32le(p)); }
inline u64 rd64be(const u8* p) { return std::byteswap(rd64le(p)); }

inline bool checked_mul_u64(u64 a, u64 b, u64& out) {
    if (a != 0 && b > ~u64(0) / a) return false;
    out = a * b;
    return true;
}

inline const u8* checked_slice(const u8* data, usize size, u64 off, u64 len) {
    if (!data || off > u64(size) || len > u64(size) - off) return nullptr;
    return data + usize(off);
}

inline bool read_uleb(const u8* buf, usize size, usize& pos, u64& out) {
    u64 result = 0;
    unsigned shift = 0;
    while (pos < size) {
        u8 b = buf[pos++];
        if (shift >= 64 || (shift == 63 && (b & 0x7fu) > 1u)) return false;
        result |= u64(b & 0x7fu) << shift;
        if (!(b & 0x80u)) {
            out = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

struct TrieWalkState {
    UnorderedSet<usize> visited;
    usize visits = 0;
    static constexpr int kMaxDepth = 128;
    static constexpr usize kMaxVisits = 1000000;
    static constexpr usize kMaxPrefix = 4096;
};

inline void walk_macho_trie(const u8* base, usize size, usize off, String& prefix, Vec<String>& out,
                            TrieWalkState& st, int depth = 0) {
    if (off >= size || depth > TrieWalkState::kMaxDepth || st.visits >= TrieWalkState::kMaxVisits) return;
    if (!st.visited.insert(off).second) return;
    ++st.visits;

    usize p = off;
    u64 term_size = 0;
    if (!read_uleb(base, size, p, term_size)) return;
    if (term_size > u64(size - p)) return;
    if (term_size > 0 && out.size() < TrieWalkState::kMaxVisits) {
        StringView sv(prefix);
        if (sv.starts_with("_")) sv.remove_prefix(1);
        if (!sv.empty() && sv[0] != '$') out.push_back(String(sv));
    }
    p += usize(term_size);
    if (p >= size) return;
    u8 children = base[p++];
    for (u8 i = 0; i < children && p < size && st.visits < TrieWalkState::kMaxVisits; ++i) {
        usize start = prefix.size();
        bool overlong = false;
        while (p < size && base[p] != 0) {
            if (prefix.size() < TrieWalkState::kMaxPrefix) prefix.push_back(char(base[p]));
            else overlong = true;
            ++p;
        }
        if (p >= size) {
            prefix.resize(start);
            return;
        }
        ++p; // NUL
        u64 child_off = 0;
        if (!read_uleb(base, size, p, child_off)) {
            prefix.resize(start);
            return;
        }
        if (!overlong && child_off < u64(size))
            walk_macho_trie(base, size, usize(child_off), prefix, out, st, depth + 1);
        prefix.resize(start);
    }
}

inline bool parse_macho_slice(const u8* data, usize size, bool a64, DynLib& out, Vec<String>* reexports = nullptr) {
    if (!checked_slice(data, size, 0, 32) || rd32le(data) != 0xfeedfacfu) return false;
    u32 cputype = rd32le(data + 4);
    u32 want_cpu = a64 ? 0x0100000cu : 0x01000007u; // CPU_TYPE_ARM64 vs CPU_TYPE_X86_64
    if (cputype != want_cpu) return false;
    u32 ncmds = rd32le(data + 16);
    u32 sizeofcmds = rd32le(data + 20);
    if (!checked_slice(data, size, 32, sizeofcmds)) return false;

    u32 symoff = 0, nsyms = 0, stroff = 0, strsize = 0;
    u32 exp_off = 0, exp_size = 0;
    bool had_id_dylib = false;
    usize cmds_end = 32 + usize(sizeofcmds);
    usize off = 32;
    for (u32 i = 0; i < ncmds; ++i) {
        const u8* lc = checked_slice(data, cmds_end, off, 8);
        if (!lc) return false;
        u32 cmd = rd32le(lc);
        u32 cmdsize = rd32le(lc + 4);
        if (cmdsize < 8 || !checked_slice(data, cmds_end, off, cmdsize)) return false;
        if ((cmd == 0xdu || cmd == 0x8000001fu) && cmdsize >= 24) { // LC_ID_DYLIB or LC_REEXPORT_DYLIB
            u32 name_off = rd32le(lc + 8);
            if (name_off < cmdsize) {
                const char* s = reinterpret_cast<const char*>(lc + name_off);
                usize max_len = cmdsize - name_off;
                usize len = 0;
                while (len < max_len && s[len]) ++len;
                if (len > 0) {
                    if (cmd == 0xdu) {
                        out.install_name.assign(s, len);
                        had_id_dylib = true;
                    } else if (reexports) {
                        reexports->push_back(String(s, len));
                    }
                }
            }
        } else if ((cmd == 0x80000022u || cmd == 0x22u) && cmdsize >= 48) { // LC_DYLD_INFO[_ONLY]
            exp_off = rd32le(lc + 40);
            exp_size = rd32le(lc + 44);
        } else if (cmd == 0x80000033u && cmdsize >= 16) { // LC_DYLD_EXPORTS_TRIE
            exp_off = rd32le(lc + 8);
            exp_size = rd32le(lc + 12);
        } else if (cmd == 0x2u && cmdsize >= 24) { // LC_SYMTAB
            symoff = rd32le(lc + 8);
            nsyms = rd32le(lc + 12);
            stroff = rd32le(lc + 16);
            strsize = rd32le(lc + 20);
        }
        off += cmdsize;
    }

    UnorderedSet<String> seen(out.symbols.begin(), out.symbols.end());
    auto add_sym = [&](StringView sv) {
        if (sv.starts_with("_")) sv.remove_prefix(1);
        if (!sv.empty() && sv[0] != '$' && seen.insert(String(sv)).second) out.symbols.push_back(String(sv));
    };

    if (exp_off && exp_size) {
        const u8* trie = checked_slice(data, size, exp_off, exp_size);
        if (!trie) return false;
        Vec<String> trie_syms;
        String prefix;
        TrieWalkState st;
        walk_macho_trie(trie, exp_size, 0, prefix, trie_syms, st, 0);
        for (const String& s : trie_syms) add_sym(s);
    }
    if (symoff && nsyms && stroff && strsize) {
        u64 sym_bytes = 0;
        const u8* syms = checked_mul_u64(nsyms, 16u, sym_bytes)
            ? checked_slice(data, size, symoff, sym_bytes)
            : nullptr;
        const u8* strs = checked_slice(data, size, stroff, strsize);
        if (syms && strs) {
            const char* strtab = reinterpret_cast<const char*>(strs);
            for (u32 i = 0; i < nsyms; ++i) {
                const u8* e = syms + usize(i) * 16;
                u32 n_strx = rd32le(e);
                u8 n_type = e[4];
                if ((n_type & 0xe0u) != 0) continue; // STAB debug entry
                if ((n_type & 0x01u) == 0) continue; // not N_EXT
                u8 type = n_type & 0x0eu;
                if (type != 0x0eu && type != 0x0cu) continue; // N_SECT or N_INDR
                if (n_strx >= strsize) continue;
                const char* s = strtab + n_strx;
                usize len = 0;
                while (n_strx + len < strsize && s[len]) ++len;
                add_sym(StringView(s, len));
            }
        }
    }
    if (out.install_name.empty() && !out.symbols.empty()) out.install_name = out.path;
    return !out.symbols.empty() || had_id_dylib || (reexports && !reexports->empty());
}

inline bool parse_macho(const String& bytes, bool a64, DynLib& out, Vec<String>* reexports = nullptr) {
    const auto* data = reinterpret_cast<const u8*>(bytes.data());
    usize size = bytes.size();
    if (size < 32) return false;
    u32 magic_le = rd32le(data);
    if (magic_le == 0xfeedfacfu) return parse_macho_slice(data, size, a64, out, reexports);
    u32 magic_be = rd32be(data);
    u32 want_cpu = a64 ? 0x0100000cu : 0x01000007u;
    // 32-bit Universal / Fat Mach-O (FAT_MAGIC 0xcafebabe / FAT_CIGAM 0xbebafeca)
    if (magic_be == 0xcafebabeu) {
        u32 nfat = rd32be(data + 4);
        u64 tbl_bytes = 0;
        if (!checked_mul_u64(nfat, 20u, tbl_bytes)) return false;
        const u8* tbl = checked_slice(data, size, 8, tbl_bytes);
        if (!tbl) return false;
        for (u32 i = 0; i < nfat; ++i) {
            const u8* f = tbl + usize(i) * 20;
            u32 cputype = rd32be(f);
            u32 offset = rd32be(f + 8);
            u32 fsize = rd32be(f + 12);
            if (cputype == want_cpu) {
                const u8* slice = checked_slice(data, size, offset, fsize);
                if (slice) return parse_macho_slice(slice, fsize, a64, out, reexports);
            }
        }
        return false;
    }
    // 64-bit Universal / Fat Mach-O (FAT_MAGIC_64 0xcafebabf / FAT_CIGAM_64 0xbfbafeca)
    if (magic_be == 0xcafebabfu) {
        u32 nfat = rd32be(data + 4);
        u64 tbl_bytes = 0;
        if (!checked_mul_u64(nfat, 32u, tbl_bytes)) return false;
        const u8* tbl = checked_slice(data, size, 8, tbl_bytes);
        if (!tbl) return false;
        for (u32 i = 0; i < nfat; ++i) {
            const u8* f = tbl + usize(i) * 32;
            u32 cputype = rd32be(f);
            u64 offset = rd64be(f + 8);
            u64 fsize = rd64be(f + 16);
            if (cputype == want_cpu) {
                const u8* slice = checked_slice(data, size, offset, fsize);
                if (slice) return parse_macho_slice(slice, usize(fsize), a64, out, reexports);
            }
        }
        return false;
    }
    return false;
}

inline bool parse_tbd(const String& text, bool a64, DynLib& out, Vec<String>* reexports = nullptr) {
    if (!StringView(text).starts_with("--- !tapi-tbd")) return false;
    UnorderedSet<String> seen(out.symbols.begin(), out.symbols.end());
    auto trim = [](StringView s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
            s.remove_prefix(1);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
            s.remove_suffix(1);
        return s;
    };
    auto unquote = [](StringView s) {
        if (s.size() >= 2 && ((s.front() == '\'' && s.back() == '\'') || (s.front() == '"' && s.back() == '"'))) {
            s.remove_prefix(1);
            s.remove_suffix(1);
        }
        return s;
    };

    enum class Sec : u8 { None, Exports, Reexports };
    Sec sec = Sec::None;
    bool target_ok = true;
    bool in_list = false;
    bool in_targets = false;
    bool list_is_reexp = false;
    String targets_buf;
    String list_buf;

    auto flush_targets = [&] {
        target_ok = false;
        usize p = 0;
        while (p < targets_buf.size()) {
            while (p < targets_buf.size()
                   && (targets_buf[p] == ' ' || targets_buf[p] == '\t' || targets_buf[p] == ','
                       || targets_buf[p] == '[' || targets_buf[p] == ']'))
                ++p;
            if (p >= targets_buf.size()) break;
            usize start = p;
            bool q = (targets_buf[p] == '\'' || targets_buf[p] == '"');
            char qc = q ? targets_buf[p++] : '\0';
            while (p < targets_buf.size()) {
                if (q) {
                    if (targets_buf[p++] == qc) break;
                } else if (targets_buf[p] == ',' || targets_buf[p] == ']' || targets_buf[p] == ' '
                           || targets_buf[p] == '\t')
                    break;
                else ++p;
            }
            StringView tok = unquote(trim(StringView(targets_buf).substr(start, p - start)));
            if (a64) {
                if (tok == "arm64-macos" || tok == "arm64e-macos" || tok == "arm64-macosx"
                    || tok == "arm64" || tok == "arm64e") {
                    target_ok = true;
                    break;
                }
            } else {
                if (tok == "x86_64-macos" || tok == "x86_64h-macos" || tok == "x86_64-macosx"
                    || tok == "x86_64" || tok == "x86_64h") {
                    target_ok = true;
                    break;
                }
            }
        }
        targets_buf.clear();
        in_targets = false;
    };
    auto flush_list = [&] {
        if (target_ok) {
            usize p = 0;
            while (p < list_buf.size()) {
                while (p < list_buf.size()
                       && (list_buf[p] == ' ' || list_buf[p] == '\t' || list_buf[p] == ','
                           || list_buf[p] == '[' || list_buf[p] == ']'))
                    ++p;
                if (p >= list_buf.size()) break;
                usize start = p;
                bool q = (list_buf[p] == '\'' || list_buf[p] == '"');
                char qc = q ? list_buf[p++] : '\0';
                while (p < list_buf.size()) {
                    if (q) {
                        if (list_buf[p++] == qc) break;
                    } else if (list_buf[p] == ',' || list_buf[p] == ']' || list_buf[p] == ' '
                               || list_buf[p] == '\t')
                        break;
                    else ++p;
                }
                StringView tok = unquote(trim(StringView(list_buf).substr(start, p - start)));
                if (list_is_reexp) {
                    if (reexports && !tok.empty()) reexports->push_back(String(tok));
                } else {
                    if (tok.starts_with("$")) continue;
                    if (tok.starts_with("_")) tok.remove_prefix(1);
                    if (!tok.empty() && tok[0] != '$' && seen.insert(String(tok)).second)
                        out.symbols.push_back(String(tok));
                }
            }
        }
        list_buf.clear();
        in_list = false;
    };

    usize pos = 0;
    while (pos < text.size()) {
        usize eol = text.find('\n', pos);
        if (eol == String::npos) eol = text.size();
        StringView line = StringView(text).substr(pos, eol - pos);
        pos = eol + 1;
        StringView t = trim(line);
        if (t.empty() || t.starts_with("#")) continue;
        if (t == "..." || t.starts_with("---")) {
            if (in_list) flush_list();
            if (in_targets) flush_targets();
            sec = Sec::None;
            continue;
        }
        if (in_targets) {
            targets_buf += " ";
            targets_buf += t;
            if (t.contains(']')) flush_targets();
            continue;
        }
        if (in_list) {
            list_buf += " ";
            list_buf += t;
            if (t.contains(']')) flush_list();
            continue;
        }
        if (t.starts_with("install-name:") && out.install_name.empty()) {
            out.install_name = String(unquote(trim(t.substr(13))));
        } else if (t.starts_with("exports:")) {
            sec = Sec::Exports;
            target_ok = true;
        } else if (t.starts_with("reexported-libraries:")) {
            sec = Sec::Reexports;
            target_ok = true;
        } else if (sec != Sec::None && (t.starts_with("- targets:") || t.starts_with("targets:")
                                        || t.starts_with("- archs:") || t.starts_with("archs:"))) {
            usize colon = t.find(':');
            StringView rest = trim(t.substr(colon + 1));
            targets_buf = String(rest);
            if (rest.contains(']')) flush_targets();
            else in_targets = true;
        } else if (sec == Sec::Exports && (t.starts_with("symbols:") || t.starts_with("weak-symbols:"))) {
            usize colon = t.find(':');
            StringView rest = trim(t.substr(colon + 1));
            list_buf = String(rest);
            list_is_reexp = false;
            if (rest.contains(']')) flush_list();
            else in_list = true;
        } else if (sec == Sec::Reexports && t.starts_with("libraries:")) {
            StringView rest = trim(t.substr(10));
            list_buf = String(rest);
            list_is_reexp = true;
            if (rest.contains(']')) flush_list();
            else in_list = true;
        } else if (!line.empty() && line[0] != ' ' && line[0] != '-') {
            sec = Sec::None;
        }
    }
    if (in_list) flush_list();
    return !out.install_name.empty();
}

inline bool parse_elf64_so(const String& bytes, bool a64, DynLib& out) {
    const auto* data = reinterpret_cast<const u8*>(bytes.data());
    usize size = bytes.size();
    if (!checked_slice(data, size, 0, 64)) return false;
    if (data[0] != 0x7f || data[1] != 'E' || data[2] != 'L' || data[3] != 'F') return false;
    if (data[4] != 2 || data[5] != 1) return false; // 64-bit little-endian
    u16 e_machine = rd16le(data + 18);
    if (e_machine != (a64 ? 183u : 62u)) return false; // EM_AARCH64 vs EM_X86_64
    u64 shoff = rd64le(data + 40);
    u16 shentsize = rd16le(data + 58);
    u16 shnum = rd16le(data + 60);
    u64 sh_bytes = 0;
    if (!shoff || !shnum || shentsize < 64 || !checked_mul_u64(shnum, shentsize, sh_bytes)) return false;
    const u8* sh_base = checked_slice(data, size, shoff, sh_bytes);
    if (!sh_base) return false;

    u64 dynsym_off = 0, dynsym_sz = 0, dynsym_ent = 24;
    u32 dynsym_link = 0;
    u64 dyn_off = 0, dyn_sz = 0;
    u32 dyn_link = 0;
    auto sh_at = [&](u32 idx) -> const u8* { return sh_base + usize(idx) * usize(shentsize); };

    for (u16 i = 0; i < shnum; ++i) {
        const u8* sh = sh_at(i);
        u32 type = rd32le(sh + 4);
        if (type == 11u) { // SHT_DYNSYM
            dynsym_off = rd64le(sh + 24);
            dynsym_sz = rd64le(sh + 32);
            dynsym_link = rd32le(sh + 40);
            dynsym_ent = rd64le(sh + 56);
        } else if (type == 6u) { // SHT_DYNAMIC
            dyn_off = rd64le(sh + 24);
            dyn_sz = rd64le(sh + 32);
            dyn_link = rd32le(sh + 40);
        } else if (type == 0x6ffffff6u) { // SHT_GNU_HASH: validate bounds against wrap/truncation
            u64 gh_off = rd64le(sh + 24);
            u64 gh_sz = rd64le(sh + 32);
            if (gh_sz && !checked_slice(data, size, gh_off, gh_sz)) return false;
        }
    }
    if (dyn_off && dyn_sz && dyn_link < shnum) {
        const u8* dyn_sec = checked_slice(data, size, dyn_off, dyn_sz);
        const u8* strsh = sh_at(dyn_link);
        u64 stroff = rd64le(strsh + 24), strsz = rd64le(strsh + 32);
        const u8* str_sec = checked_slice(data, size, stroff, strsz);
        if (dyn_sec && str_sec) {
            const char* strs = reinterpret_cast<const char*>(str_sec);
            for (u64 p = 0; dyn_sz >= 16 && p <= dyn_sz - 16; p += 16) {
                i64 tag = i64(rd64le(dyn_sec + usize(p)));
                u64 val = rd64le(dyn_sec + usize(p) + 8);
                if (tag == 0) break;
                if (tag == 14 && val < strsz) { // DT_SONAME
                    const char* s = strs + usize(val);
                    u64 len = 0;
                    while (len < strsz - val && s[len]) ++len;
                    if (out.install_name.empty()) out.install_name.assign(s, usize(len));
                }
            }
        }
    }
    if (dynsym_off && dynsym_sz && dynsym_ent >= 24 && dynsym_ent <= dynsym_sz && dynsym_link < shnum) {
        const u8* dynsym_sec = checked_slice(data, size, dynsym_off, dynsym_sz);
        const u8* strsh = sh_at(dynsym_link);
        u64 stroff = rd64le(strsh + 24), strsz = rd64le(strsh + 32);
        const u8* str_sec = checked_slice(data, size, stroff, strsz);
        if (dynsym_sec && str_sec) {
            const char* strs = reinterpret_cast<const char*>(str_sec);
            UnorderedSet<String> seen(out.symbols.begin(), out.symbols.end());
            for (u64 p = 0; p <= dynsym_sz - dynsym_ent; p += dynsym_ent) {
                const u8* e = dynsym_sec + usize(p);
                u32 st_name = rd32le(e);
                u8 st_info = e[4];
                u16 st_shndx = rd16le(e + 6);
                u8 bind = st_info >> 4;
                u8 type = st_info & 0xfu;
                if (st_shndx == 0) continue; // SHN_UNDEF
                if (bind != 1 && bind != 2) continue; // STB_GLOBAL or STB_WEAK
                if (type != 2 && type != 10 && type != 0) continue; // FUNC, IFUNC, NOTYPE
                if (u64(st_name) >= strsz) continue;
                const char* s = strs + st_name;
                u64 len = 0;
                while (len < strsz - u64(st_name) && s[len]) ++len;
                if (len > 0 && seen.insert(String(s, usize(len))).second) out.symbols.push_back(String(s, usize(len)));
            }
        }
    }
    if (out.install_name.empty()) {
        usize sl = out.path.rfind('/');
        out.install_name = sl == String::npos ? out.path : out.path.substr(sl + 1);
    }
    return !out.symbols.empty();
}

// Parse GNU ld script GROUP(...) / INPUT(...) / AS_NEEDED(...), stripping /* ... */ and # comments
// and handling quoted paths and relative filenames.
inline Vec<String> parse_ld_script_paths(StringView text, const String& script_path, bool a64) {
    Vec<String> toks;
    usize i = 0, n = text.size();
    while (i < n) {
        char c = text[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == ',' || c == ';') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(text[i] == '*' && text[i + 1] == '/')) ++i;
            i = (i + 1 < n) ? i + 2 : n;
            continue;
        }
        if (c == '#') {
            while (i < n && text[i] != '\n') ++i;
            continue;
        }
        if (c == '(' || c == ')') {
            toks.push_back(String(1, c));
            ++i;
            continue;
        }
        if (c == '"') {
            ++i;
            String s;
            while (i < n && text[i] != '"') {
                if (text[i] == '\\' && i + 1 < n) ++i;
                s.push_back(text[i++]);
            }
            if (i < n && text[i] == '"') ++i;
            if (!s.empty()) toks.push_back(std::move(s));
            continue;
        }
        usize start = i;
        while (i < n) {
            char ch = text[i];
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == ',' || ch == ';'
                || ch == '(' || ch == ')' || ch == '"' || ch == '#'
                || (ch == '/' && i + 1 < n && text[i + 1] == '*'))
                break;
            ++i;
        }
        if (i > start) toks.push_back(String(text.substr(start, i - start)));
    }

    String script_dir;
    if (usize sl = script_path.rfind('/'); sl != String::npos) script_dir = script_path.substr(0, sl);
    auto resolve_entry = [&](const String& raw) -> String {
        if (raw.empty() || raw[0] == '-' || !raw.contains(".so")) return {};
        if (raw.ends_with(".a") || raw.ends_with(".o")) return {};
        if (raw[0] == '/') return file_ok(raw) ? raw : String{};
        if (!script_dir.empty()) {
            String cand = script_dir + "/" + raw;
            if (file_ok(cand)) return cand;
        }
        if (file_ok(raw)) return raw;
        const char* sys_dirs_a64[] = {"/lib/aarch64-linux-gnu", "/usr/lib/aarch64-linux-gnu", "/usr/lib64", "/usr/lib", "/lib64", "/lib"};
        const char* sys_dirs_x64[] = {"/lib/x86_64-linux-gnu", "/usr/lib/x86_64-linux-gnu", "/usr/lib64", "/usr/lib", "/lib64", "/lib"};
        for (const char* d : (a64 ? sys_dirs_a64 : sys_dirs_x64)) {
            String cand = String(d) + "/" + raw;
            if (file_ok(cand)) return cand;
        }
        return {};
    };

    Vec<String> paths;
    usize k = 0;
    auto parse_group = [&](auto&& self) -> void {
        if (k >= toks.size() || toks[k] != "(") return;
        ++k; // consume '('
        while (k < toks.size() && toks[k] != ")") {
            const String& t = toks[k];
            if (t == "AS_NEEDED" || t == "GROUP" || t == "INPUT") {
                ++k;
                if (k < toks.size() && toks[k] == "(") self(self);
                continue;
            }
            if (t == "(") {
                self(self);
                continue;
            }
            String resolved = resolve_entry(t);
            if (!resolved.empty()) paths.push_back(std::move(resolved));
            ++k;
        }
        if (k < toks.size() && toks[k] == ")") ++k;
    };

    while (k < toks.size()) {
        if (toks[k] == "GROUP" || toks[k] == "INPUT") {
            ++k;
            if (k < toks.size() && toks[k] == "(") parse_group(parse_group);
        } else {
            ++k;
        }
    }
    return paths;
}

inline bool load_dyn_libs_impl(const String& path, bool a64, Vec<DynLib>& out_libs, UnorderedSet<String>& visited, int depth) {
    if (depth > 8 || !visited.insert(path).second) return false;
    String bytes = read_file(path.c_str());
    if (bytes.empty()) return false;

    DynLib cur;
    cur.path = path;
    Vec<String> reexports;
    if (parse_tbd(bytes, a64, cur, &reexports)) {
        for (const String& rx : reexports) {
            String rx_path = resolve_tbd_reexport(path, rx);
            if (!rx_path.empty()) {
                Vec<DynLib> subs;
                if (load_dyn_libs_impl(rx_path, a64, subs, visited, depth + 1)) {
                    UnorderedSet<String> seen(cur.symbols.begin(), cur.symbols.end());
                    for (const DynLib& sub : subs)
                        for (const String& sym : sub.symbols)
                            if (seen.insert(sym).second) cur.symbols.push_back(sym);
                }
            }
        }
        if (!cur.symbols.empty()) {
            out_libs.push_back(std::move(cur));
            return true;
        }
        return false;
    }
    if (parse_macho(bytes, a64, cur, &reexports)) {
        for (const String& rx : reexports) {
            if (file_ok(rx)) {
                Vec<DynLib> subs;
                if (load_dyn_libs_impl(rx, a64, subs, visited, depth + 1)) {
                    UnorderedSet<String> seen(cur.symbols.begin(), cur.symbols.end());
                    for (const DynLib& sub : subs)
                        for (const String& sym : sub.symbols)
                            if (seen.insert(sym).second) cur.symbols.push_back(sym);
                }
            }
        }
        if (!cur.symbols.empty() || !cur.install_name.empty()) {
            out_libs.push_back(std::move(cur));
            return true;
        }
        return false;
    }
    if (parse_elf64_so(bytes, a64, cur)) {
        out_libs.push_back(std::move(cur));
        return true;
    }

    // Handle GNU ld linker script wrappers: GROUP ( ... ) / INPUT ( ... ) / AS_NEEDED ( ... )
    if (bytes.size() < 65536 && (bytes.contains("GROUP") || bytes.contains("INPUT"))) {
        Vec<String> entries = parse_ld_script_paths(bytes, path, a64);
        bool any = false;
        for (const String& cand : entries) {
            if (load_dyn_libs_impl(cand, a64, out_libs, visited, depth + 1)) any = true;
        }
        return any;
    }
    return false;
}

inline String find_versioned_so(const String& dir, StringView name) {
    DIR* d = opendir(dir.c_str());
    if (!d) return {};
    String prefix = "lib" + String(name) + ".so.";
    String best;
    while (struct dirent* ent = readdir(d)) {
        StringView fn(ent->d_name);
        if (!fn.starts_with(prefix)) continue;
        if (fn.ends_with(".debug") || fn.ends_with(".a") || fn.ends_with(".o")) continue;
        String cand = dir + "/" + String(fn);
        if (file_ok(cand) && (best.empty() || fn.size() < best.size() || (fn.size() == best.size() && fn > best)))
            best = String(fn);
    }
    closedir(d);
    return best.empty() ? String{} : dir + "/" + best;
}

} // namespace detail

inline bool load_dyn_libs(const String& path, Vec<DynLib>& out_libs, bool a64 = true) {
    out_libs.clear();
    UnorderedSet<String> visited;
    return detail::load_dyn_libs_impl(path, a64, out_libs, visited, 0);
}

inline bool load_dyn_lib(const String& path, DynLib& out, bool a64 = true) {
    out = {};
    out.path = path;
    Vec<DynLib> libs;
    if (!load_dyn_libs(path, libs, a64) || libs.empty()) return false;
    out = std::move(libs[0]);
    if (libs.size() > 1) {
        UnorderedSet<String> seen(out.symbols.begin(), out.symbols.end());
        for (usize i = 1; i < libs.size(); ++i) {
            if (out.install_name.empty()) out.install_name = libs[i].install_name;
            for (const String& sym : libs[i].symbols)
                if (seen.insert(sym).second) out.symbols.push_back(sym);
        }
    }
    return true;
}

inline String find_dyn_lib(StringView name, const Vec<String>& lib_dirs, bool macos, bool a64,
                           StringView sysroot = {}) {
    Vec<String> dirs = lib_dirs;
    if (macos) {
        dirs.push_back("/opt/homebrew/lib");
        dirs.push_back("/usr/local/lib");
        dirs.push_back("/usr/lib");
        if (!sysroot.empty()) dirs.push_back(String(sysroot) + "/usr/lib");
        if (const char* sdk = std::getenv("SDKROOT"); sdk && *sdk) dirs.push_back(String(sdk) + "/usr/lib");
        dirs.push_back("/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/usr/lib");
        dirs.push_back("/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk/usr/lib");
    } else {
        if (a64) {
            dirs.push_back("/lib/aarch64-linux-gnu");
            dirs.push_back("/usr/lib/aarch64-linux-gnu");
        } else {
            dirs.push_back("/lib/x86_64-linux-gnu");
            dirs.push_back("/usr/lib/x86_64-linux-gnu");
        }
        dirs.push_back("/usr/local/lib");
        dirs.push_back("/usr/lib64");
        dirs.push_back("/usr/lib");
        dirs.push_back("/lib64");
        dirs.push_back("/lib");
    }
    for (const String& dir : dirs) {
        if (name.starts_with(':')) {
            String p = dir + "/" + String(name.substr(1));
            if (detail::file_ok(p)) return p;
            continue;
        }
        if (macos) {
            for (const char* ext : {".dylib", ".tbd"}) {
                String p = dir + "/lib" + String(name) + ext;
                if (detail::file_ok(p)) return p;
            }
        } else {
            String p = dir + "/lib" + String(name) + ".so";
            if (detail::file_ok(p)) return p;
            if (String v = detail::find_versioned_so(dir, name); !v.empty()) return v;
        }
    }
    return {};
}

inline String find_framework(StringView name, const Vec<String>& fw_dirs, StringView sysroot = {}) {
    Vec<String> dirs = fw_dirs;
    dirs.push_back("/Library/Frameworks");
    dirs.push_back("/System/Library/Frameworks");
    if (!sysroot.empty()) dirs.push_back(String(sysroot) + "/System/Library/Frameworks");
    if (const char* sdk = std::getenv("SDKROOT"); sdk && *sdk)
        dirs.push_back(String(sdk) + "/System/Library/Frameworks");
    dirs.push_back("/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk/System/Library/Frameworks");
    dirs.push_back("/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk/System/Library/Frameworks");
    for (const String& dir : dirs) {
        String base = dir + "/" + String(name) + ".framework/" + String(name);
        if (detail::file_ok(base + ".tbd")) return base + ".tbd";
        if (detail::file_ok(base)) return base;
    }
    return {};
}

} // namespace Ftl::DynImport
