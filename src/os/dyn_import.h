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

inline u64 read_uleb(const u8* buf, usize size, usize& pos) {
    u64 result = 0;
    unsigned shift = 0;
    while (pos < size) {
        u8 b = buf[pos++];
        result |= u64(b & 0x7fu) << shift;
        if (!(b & 0x80u)) break;
        shift += 7;
        if (shift >= 64) break;
    }
    return result;
}

inline void walk_macho_trie(const u8* base, usize size, usize off, String& prefix, Vec<String>& out, int depth = 0) {
    if (off >= size || depth > 128) return;
    usize p = off;
    u64 term_size = read_uleb(base, size, p);
    if (term_size > 0 && p + term_size <= size) {
        StringView sv(prefix);
        if (sv.starts_with("_")) sv.remove_prefix(1);
        if (!sv.empty() && sv[0] != '$') out.push_back(String(sv));
    }
    if (p + term_size > size) return;
    p += usize(term_size);
    if (p >= size) return;
    u8 children = base[p++];
    for (u8 i = 0; i < children && p < size; ++i) {
        usize start = prefix.size();
        while (p < size && base[p] != 0) prefix.push_back(char(base[p++]));
        if (p < size) ++p; // NUL
        u64 child_off = read_uleb(base, size, p);
        walk_macho_trie(base, size, usize(child_off), prefix, out, depth + 1);
        prefix.resize(start);
    }
}

inline bool parse_macho_slice(const u8* data, usize size, bool a64, DynLib& out, Vec<String>* reexports = nullptr) {
    if (size < 32 || rd32le(data) != 0xfeedfacfu) return false;
    u32 cputype = rd32le(data + 4);
    u32 want_cpu = a64 ? 0x0100000cu : 0x01000007u; // CPU_TYPE_ARM64 vs CPU_TYPE_X86_64
    if (cputype != want_cpu) return false;
    u32 ncmds = rd32le(data + 16);
    u32 sizeofcmds = rd32le(data + 20);
    if (32u + sizeofcmds > size) return false;

    u32 symoff = 0, nsyms = 0, stroff = 0, strsize = 0;
    u32 exp_off = 0, exp_size = 0;
    usize off = 32;
    for (u32 i = 0; i < ncmds && off + 8 <= size; ++i) {
        u32 cmd = rd32le(data + off);
        u32 cmdsize = rd32le(data + off + 4);
        if (cmdsize < 8 || off + cmdsize > size) break;
        if ((cmd == 0xdu || cmd == 0x8000001fu) && cmdsize >= 24) { // LC_ID_DYLIB or LC_REEXPORT_DYLIB
            u32 name_off = rd32le(data + off + 8);
            if (name_off < cmdsize) {
                const char* s = reinterpret_cast<const char*>(data + off + name_off);
                usize max_len = cmdsize - name_off;
                usize len = 0;
                while (len < max_len && s[len]) ++len;
                if (len > 0) {
                    if (cmd == 0xdu) out.install_name.assign(s, len);
                    else if (reexports) reexports->push_back(String(s, len));
                }
            }
        } else if ((cmd == 0x80000022u || cmd == 0x22u) && cmdsize >= 48) { // LC_DYLD_INFO[_ONLY]
            exp_off = rd32le(data + off + 40);
            exp_size = rd32le(data + off + 44);
        } else if (cmd == 0x80000033u && cmdsize >= 16) { // LC_DYLD_EXPORTS_TRIE
            exp_off = rd32le(data + off + 8);
            exp_size = rd32le(data + off + 12);
        } else if (cmd == 0x2u && cmdsize >= 24) { // LC_SYMTAB
            symoff = rd32le(data + off + 8);
            nsyms = rd32le(data + off + 12);
            stroff = rd32le(data + off + 16);
            strsize = rd32le(data + off + 20);
        }
        off += cmdsize;
    }

    UnorderedSet<String> seen(out.symbols.begin(), out.symbols.end());
    auto add_sym = [&](StringView sv) {
        if (sv.starts_with("_")) sv.remove_prefix(1);
        if (!sv.empty() && sv[0] != '$' && seen.insert(String(sv)).second) out.symbols.push_back(String(sv));
    };

    if (exp_off && exp_size && usize(exp_off) + usize(exp_size) <= size) {
        Vec<String> trie_syms;
        String prefix;
        walk_macho_trie(data + exp_off, exp_size, 0, prefix, trie_syms);
        for (const String& s : trie_syms) add_sym(s);
    }
    if (symoff && nsyms && stroff && strsize && usize(symoff) + usize(nsyms) * 16 <= size
        && usize(stroff) + usize(strsize) <= size) {
        const char* strtab = reinterpret_cast<const char*>(data + stroff);
        for (u32 i = 0; i < nsyms; ++i) {
            const u8* e = data + symoff + usize(i) * 16;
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
    if (out.install_name.empty()) out.install_name = out.path;
    return !out.symbols.empty() || !out.install_name.empty();
}

inline bool parse_macho(const String& bytes, bool a64, DynLib& out, Vec<String>* reexports = nullptr) {
    const auto* data = reinterpret_cast<const u8*>(bytes.data());
    usize size = bytes.size();
    if (size < 32) return false;
    u32 magic = rd32le(data);
    if (magic == 0xfeedfacfu) return parse_macho_slice(data, size, a64, out, reexports);
    // Universal / Fat Mach-O (big-endian 0xcafebabe -> LE 0xbebafeca)
    if (magic == 0xbebafecau) {
        u32 nfat = rd32be(data + 4);
        u32 want_cpu = a64 ? 0x0100000cu : 0x01000007u;
        for (u32 i = 0; i < nfat && 8 + usize(i + 1) * 20 <= size; ++i) {
            const u8* f = data + 8 + usize(i) * 20;
            u32 cputype = rd32be(f);
            u32 offset = rd32be(f + 8);
            u32 fsize = rd32be(f + 12);
            if (cputype == want_cpu && usize(offset) + usize(fsize) <= size)
                return parse_macho_slice(data + offset, fsize, a64, out, reexports);
        }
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
        if (a64) {
            target_ok = targets_buf.find("arm64-macos") != String::npos
                || targets_buf.find("arm64e-macos") != String::npos
                || targets_buf.find("arm64") != String::npos;
        } else {
            target_ok = targets_buf.find("x86_64-macos") != String::npos
                || targets_buf.find("x86_64") != String::npos;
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
        } else if (sec != Sec::None && (t.starts_with("- targets:") || t.starts_with("targets:"))) {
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
    if (size < 64 || data[0] != 0x7f || data[1] != 'E' || data[2] != 'L' || data[3] != 'F') return false;
    if (data[4] != 2 || data[5] != 1) return false; // 64-bit little-endian
    u16 e_machine = rd16le(data + 18);
    if (e_machine != (a64 ? 183u : 62u)) return false; // EM_AARCH64 vs EM_X86_64
    u64 shoff = rd64le(data + 40);
    u16 shentsize = rd16le(data + 58);
    u16 shnum = rd16le(data + 60);
    if (!shoff || shentsize < 64 || shoff + usize(shnum) * shentsize > size) return false;

    u64 dynsym_off = 0, dynsym_sz = 0, dynsym_ent = 24;
    u32 dynsym_link = 0;
    u64 dyn_off = 0, dyn_sz = 0;
    u32 dyn_link = 0;
    auto sh_at = [&](u32 idx) -> const u8* { return data + shoff + usize(idx) * shentsize; };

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
        }
    }
    if (dyn_off && dyn_sz && dyn_link < shnum && dyn_off + dyn_sz <= size) {
        const u8* strsh = sh_at(dyn_link);
        u64 stroff = rd64le(strsh + 24), strsz = rd64le(strsh + 32);
        if (stroff + strsz <= size) {
            const char* strs = reinterpret_cast<const char*>(data + stroff);
            for (usize p = 0; p + 16 <= dyn_sz; p += 16) {
                i64 tag = i64(rd64le(data + dyn_off + p));
                u64 val = rd64le(data + dyn_off + p + 8);
                if (tag == 0) break;
                if (tag == 14 && val < strsz) { // DT_SONAME
                    const char* s = strs + val;
                    usize len = 0;
                    while (val + len < strsz && s[len]) ++len;
                    if (out.install_name.empty()) out.install_name.assign(s, len);
                }
            }
        }
    }
    if (dynsym_off && dynsym_sz && dynsym_ent >= 24 && dynsym_link < shnum && dynsym_off + dynsym_sz <= size) {
        const u8* strsh = sh_at(dynsym_link);
        u64 stroff = rd64le(strsh + 24), strsz = rd64le(strsh + 32);
        if (stroff + strsz <= size) {
            const char* strs = reinterpret_cast<const char*>(data + stroff);
            UnorderedSet<String> seen(out.symbols.begin(), out.symbols.end());
            for (usize p = 0; p + dynsym_ent <= dynsym_sz; p += dynsym_ent) {
                const u8* e = data + dynsym_off + p;
                u32 st_name = rd32le(e);
                u8 st_info = e[4];
                u16 st_shndx = rd16le(e + 6);
                u8 bind = st_info >> 4;
                u8 type = st_info & 0xfu;
                if (st_shndx == 0) continue; // SHN_UNDEF
                if (bind != 1 && bind != 2) continue; // STB_GLOBAL or STB_WEAK
                if (type != 2 && type != 10 && type != 0) continue; // FUNC, IFUNC, NOTYPE
                if (st_name >= strsz) continue;
                const char* s = strs + st_name;
                usize len = 0;
                while (st_name + len < strsz && s[len]) ++len;
                if (len > 0 && seen.insert(String(s, len)).second) out.symbols.push_back(String(s, len));
            }
        }
    }
    if (out.install_name.empty()) {
        usize sl = out.path.rfind('/');
        out.install_name = sl == String::npos ? out.path : out.path.substr(sl + 1);
    }
    return !out.symbols.empty();
}

inline bool load_dyn_lib_impl(const String& path, bool a64, DynLib& out, UnorderedSet<String>& visited, int depth) {
    if (depth > 8 || !visited.insert(path).second) return false;
    String bytes = read_file(path.c_str());
    if (bytes.empty()) return false;

    Vec<String> reexports;
    if (parse_tbd(bytes, a64, out, &reexports)) {
        for (const String& rx : reexports) {
            String rx_path = resolve_tbd_reexport(path, rx);
            if (!rx_path.empty()) {
                DynLib sub;
                sub.path = rx_path;
                if (load_dyn_lib_impl(rx_path, a64, sub, visited, depth + 1)) {
                    UnorderedSet<String> seen(out.symbols.begin(), out.symbols.end());
                    for (const String& sym : sub.symbols)
                        if (seen.insert(sym).second) out.symbols.push_back(sym);
                }
            }
        }
        return !out.symbols.empty();
    }
    if (parse_macho(bytes, a64, out, &reexports)) {
        for (const String& rx : reexports) {
            if (file_ok(rx)) {
                DynLib sub;
                sub.path = rx;
                if (load_dyn_lib_impl(rx, a64, sub, visited, depth + 1)) {
                    UnorderedSet<String> seen(out.symbols.begin(), out.symbols.end());
                    for (const String& sym : sub.symbols)
                        if (seen.insert(sym).second) out.symbols.push_back(sym);
                }
            }
        }
        return !out.symbols.empty() || !out.install_name.empty();
    }
    if (parse_elf64_so(bytes, a64, out)) return true;

    // Handle GNU ld linker script wrappers: GROUP ( ... ) / INPUT ( ... ) / AS_NEEDED ( ... )
    if (bytes.size() < 8192 && (bytes.find("GROUP") != String::npos || bytes.find("INPUT") != String::npos)) {
        bool any = false;
        usize p = bytes.find('/');
        while (p != String::npos) {
            usize e = p;
            while (e < bytes.size() && bytes[e] != ' ' && bytes[e] != '\t' && bytes[e] != ')' && bytes[e] != '('
                   && bytes[e] != '\n' && bytes[e] != '\r' && bytes[e] != ',')
                ++e;
            String cand = bytes.substr(p, e - p);
            if (cand.contains(".so") && file_ok(cand)) {
                DynLib sub;
                sub.path = cand;
                if (load_dyn_lib_impl(cand, a64, sub, visited, depth + 1)) {
                    if (out.install_name.empty()) out.install_name = sub.install_name;
                    UnorderedSet<String> seen(out.symbols.begin(), out.symbols.end());
                    for (const String& sym : sub.symbols)
                        if (seen.insert(sym).second) out.symbols.push_back(sym);
                    any = true;
                }
            }
            p = bytes.find('/', e);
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

inline bool load_dyn_lib(const String& path, DynLib& out, bool a64 = true) {
    out = {};
    out.path = path;
    UnorderedSet<String> visited;
    return detail::load_dyn_lib_impl(path, a64, out, visited, 0);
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
