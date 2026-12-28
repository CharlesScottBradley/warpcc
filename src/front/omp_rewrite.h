// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
// Post-preprocess token-stream OpenMP 4.5 (#pragma omp / _Pragma("omp ...")) rewriter for warpcc/FTLC.

#pragma once

#include <cstdlib>
#include <cstring>

#include "front/lexer.h"

namespace Ftl::Omp {

namespace detail {

struct TokRange {
    usize beg = 0;
    usize end = 0;
    bool empty() const { return beg >= end; }
    usize size() const { return end > beg ? end - beg : 0; }
};

inline bool is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
inline bool is_ident_char(char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

inline String trim(StringView s) {
    usize a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return String(s.substr(a, b - a));
}

inline usize match_str_delim(StringView s, usize p, char open, char close) {
    usize n = s.size();
    if (p >= n || s[p] != open) return p;
    int depth = 1;
    ++p;
    while (p < n && depth > 0) {
        if (s[p] == '"' || s[p] == '\'') {
            char q = s[p++];
            while (p < n) {
                if (s[p] == '\\' && p + 1 < n) p += 2;
                else if (s[p++] == q) break;
            }
            continue;
        }
        if (s[p] == open) ++depth;
        else if (s[p] == close) --depth;
        ++p;
    }
    return p;
}

inline Vec<String> split_comma(StringView s) {
    Vec<String> out;
    int depth = 0;
    usize start = 0;
    for (usize p = 0; p < s.size(); ++p) {
        if (s[p] == '"' || s[p] == '\'') {
            char q = s[p++];
            while (p < s.size()) {
                if (s[p] == '\\' && p + 1 < s.size()) p += 2;
                else if (s[p] == q) break;
                else ++p;
            }
            continue;
        }
        if (s[p] == '(' || s[p] == '[' || s[p] == '{') ++depth;
        else if ((s[p] == ')' || s[p] == ']' || s[p] == '}') && depth > 0) --depth;
        else if (s[p] == ',' && depth == 0) {
            String t = trim(s.substr(start, p - start));
            if (!t.empty()) out.push_back(std::move(t));
            start = p + 1;
        }
    }
    String t = trim(s.substr(start));
    if (!t.empty()) out.push_back(std::move(t));
    return out;
}

struct Reduction {
    String op;
    String var;
};

struct Clauses {
    String num_threads;
    String if_cond;
    String sched_kind = "static";
    String sched_chunk;
    String crit_name;
    Vec<Reduction> reductions;
    Vec<String> privates;
    Vec<String> firstprivates;
    Vec<String> lastprivates;
    i32 collapse = 1;
    i32 atomic_order = 0; // __ATOMIC_RELAXED
    u8 atomic_kind = 0; // 0=update, 1=read, 2=write, 3=capture
    bool nowait = false;
    u8 pad_[2] = {};
};

inline Clauses parse_clauses(StringView s, bool is_critical, bool is_atomic) {
    Clauses cl;
    usize p = 0, n = s.size();
    while (p < n) {
        while (p < n && (s[p] == ' ' || s[p] == '\t' || s[p] == ',')) ++p;
        if (p >= n) break;
        if (is_critical && s[p] == '(') {
            usize end = match_str_delim(s, p, '(', ')');
            cl.crit_name = trim(s.substr(p + 1, end - p - 2));
            p = end;
            continue;
        }
        if (!is_ident_start(s[p])) { ++p; continue; }
        usize w0 = p;
        while (p < n && is_ident_char(s[p])) ++p;
        StringView kw = s.substr(w0, p - w0);
        while (p < n && (s[p] == ' ' || s[p] == '\t')) ++p;
        String arg;
        bool has_arg = false;
        if (p < n && s[p] == '(') {
            usize end = match_str_delim(s, p, '(', ')');
            arg = trim(s.substr(p + 1, end - p - 2));
            p = end;
            has_arg = true;
        }
        if (kw == "num_threads" && has_arg) cl.num_threads = arg;
        else if (kw == "if" && has_arg) cl.if_cond = arg;
        else if (kw == "nowait") cl.nowait = true;
        else if (kw == "collapse" && has_arg) {
            int c = std::atoi(arg.c_str());
            if (c >= 1 && c <= 8) cl.collapse = c;
        } else if (kw == "schedule" && has_arg) {
            Vec<String> parts = split_comma(arg);
            if (!parts.empty()) {
                usize col = parts[0].rfind(':');
                cl.sched_kind = col == String::npos ? parts[0] : trim(StringView(parts[0]).substr(col + 1));
            }
            if (parts.size() >= 2) cl.sched_chunk = parts[1];
        } else if (kw == "reduction" && has_arg) {
            usize col = arg.find(':');
            if (col != String::npos) {
                String op = trim(StringView(arg).substr(0, col));
                Vec<String> vars = split_comma(StringView(arg).substr(col + 1));
                for (String& v : vars) cl.reductions.push_back({op, std::move(v)});
            }
        } else if (kw == "private" && has_arg) {
            for (String& v : split_comma(arg)) cl.privates.push_back(std::move(v));
        } else if (kw == "firstprivate" && has_arg) {
            for (String& v : split_comma(arg)) cl.firstprivates.push_back(std::move(v));
        } else if (kw == "lastprivate" && has_arg) {
            for (String& v : split_comma(arg)) cl.lastprivates.push_back(std::move(v));
        } else if (is_atomic) {
            if (kw == "read") cl.atomic_kind = 1;
            else if (kw == "write") cl.atomic_kind = 2;
            else if (kw == "capture") cl.atomic_kind = 3;
            else if (kw == "update") cl.atomic_kind = 0;
            else if (kw == "seq_cst") cl.atomic_order = 5;
            else if (kw == "acq_rel") cl.atomic_order = 4;
            else if (kw == "release") cl.atomic_order = 3;
            else if (kw == "acquire") cl.atomic_order = 2;
            else if (kw == "relaxed") cl.atomic_order = 0;
        }
    }
    return cl;
}

inline String red_identity_expr(const String& op, const String& ty) {
    if (op == "+" || op == "-" || op == "|" || op == "^" || op == "||") return ty + "(0)";
    if (op == "*" || op == "&&") return ty + "(1)";
    if (op == "&") return "::__warp_omp::red_init_and<" + ty + ">()";
    if (op == "max") return "::__warp_omp::red_init_max<" + ty + ">()";
    if (op == "min") return "::__warp_omp::red_init_min<" + ty + ">()";
    return ty + "(0)";
}

inline String red_combine_stmt(const String& op, const String& orig, const String& local) {
    if (op == "+" || op == "-") return orig + " += " + local + ";";
    if (op == "*") return orig + " *= " + local + ";";
    if (op == "&") return orig + " &= " + local + ";";
    if (op == "|") return orig + " |= " + local + ";";
    if (op == "^") return orig + " ^= " + local + ";";
    if (op == "&&") return orig + " = (" + orig + " && " + local + ");";
    if (op == "||") return orig + " = (" + orig + " || " + local + ");";
    if (op == "max") return "if (" + local + " > " + orig + ") " + orig + " = " + local + ";";
    if (op == "min") return "if (" + local + " < " + orig + ") " + orig + " = " + local + ";";
    return orig + " += " + local + ";";
}

inline bool in_name_list(const Vec<String>& v, const String& s) {
    for (const String& x : v) if (x == s) return true;
    return false;
}

inline bool has_fp_lp_overlap(const Clauses& cl) {
    for (const String& v : cl.firstprivates)
        if (in_name_list(cl.lastprivates, v)) return true;
    return false;
}

inline String emit_firstprivate_snapshots(const Clauses& cl, u32 id) {
    String out;
    String sid = std::to_string(id);
    for (usize k = 0; k < cl.firstprivates.size(); ++k) {
        const String& v = cl.firstprivates[k];
        String suf = sid + "_" + std::to_string(k);
        out += "const auto __omp_fpsnap_" + suf + " = " + v + "; ";
    }
    return out;
}

inline String emit_private_decls(const Clauses& cl, u32 id, bool use_fp_snapshots = false) {
    String out;
    String sid = std::to_string(id);
    for (usize k = 0; k < cl.privates.size(); ++k) {
        const String& v = cl.privates[k];
        String suf = sid + "_" + std::to_string(k);
        out += "using __omp_pty_" + suf + " = ::__warp_omp::remove_cvref_t<decltype(" + v + ")>; __omp_pty_" + suf
            + " " + v + "{}; ";
    }
    for (usize k = 0; k < cl.firstprivates.size(); ++k) {
        const String& v = cl.firstprivates[k];
        String suf = sid + "_" + std::to_string(k);
        if (in_name_list(cl.lastprivates, v)) {
            out += "auto& __omp_lpo_" + sid + "_" + v + " = " + v + "; ";
        }
        if (use_fp_snapshots) {
            out += "::__warp_omp::remove_cvref_t<decltype(__omp_fpsnap_" + suf + ")> " + v + " = __omp_fpsnap_" + suf
                + "; ";
        } else {
            String tag = "__omp_fp" + suf;
            out += "auto " + tag + " = " + v + "; auto " + v + " = " + tag + "; ";
        }
    }
    for (usize k = 0; k < cl.lastprivates.size(); ++k) {
        const String& v = cl.lastprivates[k];
        if (in_name_list(cl.firstprivates, v)) continue;
        String suf = sid + "_" + std::to_string(k);
        out += "auto& __omp_lpo_" + sid + "_" + v + " = " + v + "; using __omp_lpty_" + suf
            + " = ::__warp_omp::remove_cvref_t<decltype(__omp_lpo_" + sid + "_" + v + ")>; __omp_lpty_" + suf + " " + v
            + "{}; ";
    }
    return out;
}

inline String emit_lastprivate_copyback(const Clauses& cl, u32 id) {
    if (cl.lastprivates.empty()) return {};
    String out;
    String sid = std::to_string(id);
    for (const String& v : cl.lastprivates)
        out += "__omp_lpo_" + sid + "_" + v + " = " + v + "; ";
    return out;
}

inline String emit_red_prolog(const Clauses& cl, u32 id) {
    String out;
    String sid = std::to_string(id);
    for (usize k = 0; k < cl.reductions.size(); ++k) {
        const auto& r = cl.reductions[k];
        String suf = sid + "_" + std::to_string(k);
        String orig = "__omp_ro_" + suf;
        String ty = "__omp_rty_" + suf;
        out += "auto& " + orig + " = " + r.var + "; using " + ty + " = ::__warp_omp::remove_cvref_t<decltype(" + orig
            + ")>; " + ty + " " + r.var + " = " + red_identity_expr(r.op, ty) + "; ";
    }
    return out;
}

inline String emit_red_epilog(const Clauses& cl, u32 id) {
    if (cl.reductions.empty()) return {};
    String sid = std::to_string(id);
    String out = "{ ::__warp_omp::critical_guard __omp_rg_" + sid + "(61); ";
    for (usize k = 0; k < cl.reductions.size(); ++k) {
        const auto& r = cl.reductions[k];
        String orig = "__omp_ro_" + sid + "_" + std::to_string(k);
        out += red_combine_stmt(r.op, orig, r.var) + " ";
    }
    out += "} ";
    return out;
}

struct ForLoopTok {
    TokRange decl_type;
    TokRange lo;
    TokRange hi;
    Vec<Pair<bool, TokRange>> step_terms;
    TokRange body;
    String var_name;
    usize end_pos = 0;
    u32 var_sym = 0;
    i32 step_const = 0; // +1 or -1 when step_terms is empty
    i32 cmp_code = 0; // 0:<, 1:<=, 2:>, 3:>=, 4:!=
    u8 init_kind = 0; // 0: =, 1: {...}, 2: (...)
    bool ok = false;
    u8 pad_[2] = {};
};

struct Rewriter {
    LexResult& lx;
    const Vec<Token>& toks;
    u32 sym_pragma = 0;
    u32 next_id = 0;

    void code(StringView text, SrcLoc at, Vec<Token>& dst) {
        Ftl::lex_code(text, at, lx, dst);
    }

    void copy_raw(TokRange r, Vec<Token>& dst) const {
        if (r.beg < r.end) dst.insert(dst.end(), toks.begin() + r.beg, toks.begin() + r.end);
    }

    bool is_omp_pragma(usize k, usize end, StringView* payload = nullptr) const {
        if (k + 3 >= end) return false;
        if (toks[k].kind != Tok::Ident || toks[k].sym != sym_pragma) return false;
        if (toks[k + 1].kind != Tok::LParen || toks[k + 2].kind != Tok::StrLit || toks[k + 3].kind != Tok::RParen)
            return false;
        StringView s = lx.strings[toks[k + 2].str];
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
        if (!s.starts_with("omp")) return false;
        if (s.size() > 3 && s[3] != ' ' && s[3] != '\t' && s[3] != '\r' && s[3] != '\n') return false;
        if (payload) *payload = s.substr(3);
        return true;
    }

    usize match_delim(usize p, usize end, Tok open_k, Tok close_k) const {
        if (p >= end || toks[p].kind != open_k) return p;
        int depth = 1;
        ++p;
        while (p < end && depth > 0) {
            if (toks[p].kind == open_k) ++depth;
            else if (toks[p].kind == close_k) --depth;
            ++p;
        }
        return p;
    }

    static bool is_standalone_dir(StringView payload) {
        usize a = 0;
        while (a < payload.size() && (payload[a] == ' ' || payload[a] == '\t')) ++a;
        usize b = a;
        while (b < payload.size() && is_ident_char(payload[b])) ++b;
        StringView w = payload.substr(a, b - a);
        return w == "barrier" || w == "flush" || w == "taskwait" || w == "simd";
    }

    usize extract_stmt(usize p, usize end) const {
        if (p >= end) return p;
        // Skip leading C++23 [[...]] attributes attached to statements
        while (p + 1 < end && toks[p].kind == Tok::LBrack && toks[p + 1].kind == Tok::LBrack) {
            usize q = match_delim(p, end, Tok::LBrack, Tok::RBrack);
            if (q <= p) break;
            p = q;
        }
        if (p >= end) return p;
        StringView inner_omp;
        if (is_omp_pragma(p, end, &inner_omp)) {
            if (is_standalone_dir(inner_omp)) return p + 4;
            return extract_stmt(p + 4, end);
        }
        Tok k = toks[p].kind;
        if (k == Tok::LBrace) return match_delim(p, end, Tok::LBrace, Tok::RBrace);
        if (k == Tok::KwFor || k == Tok::KwWhile || k == Tok::KwSwitch || k == Tok::KwIf) {
            usize cond_p = p + 1;
            if (k == Tok::KwIf && cond_p < end) {
                if (toks[cond_p].kind == Tok::KwConstexpr) {
                    ++cond_p;
                } else if (toks[cond_p].kind == Tok::Bang && cond_p + 1 < end
                           && toks[cond_p + 1].kind == Tok::Ident && toks[cond_p + 1].sym == S_consteval) {
                    usize q = extract_stmt(cond_p + 2, end);
                    if (q < end && toks[q].kind == Tok::KwElse) q = extract_stmt(q + 1, end);
                    return q;
                } else if (toks[cond_p].kind == Tok::Ident && toks[cond_p].sym == S_consteval) {
                    usize q = extract_stmt(cond_p + 1, end);
                    if (q < end && toks[q].kind == Tok::KwElse) q = extract_stmt(q + 1, end);
                    return q;
                }
            }
            if (cond_p < end && toks[cond_p].kind == Tok::LParen) {
                usize q = match_delim(cond_p, end, Tok::LParen, Tok::RParen);
                q = extract_stmt(q, end);
                if (k == Tok::KwIf && q < end && toks[q].kind == Tok::KwElse) q = extract_stmt(q + 1, end);
                return q;
            }
        }
        if (k == Tok::Ident && toks[p].sym == S_try && p + 1 < end && toks[p + 1].kind == Tok::LBrace) {
            usize q = match_delim(p + 1, end, Tok::LBrace, Tok::RBrace);
            while (q < end && toks[q].kind == Tok::Ident && toks[q].sym == S_catch) {
                ++q;
                if (q < end && toks[q].kind == Tok::LParen) q = match_delim(q, end, Tok::LParen, Tok::RParen);
                if (q < end && toks[q].kind == Tok::LBrace) q = match_delim(q, end, Tok::LBrace, Tok::RBrace);
            }
            return q;
        }
        if (k == Tok::KwDo) {
            usize q = extract_stmt(p + 1, end);
            if (q < end && toks[q].kind == Tok::KwWhile && q + 1 < end && toks[q + 1].kind == Tok::LParen) {
                q = match_delim(q + 1, end, Tok::LParen, Tok::RParen);
                if (q < end && toks[q].kind == Tok::Semi) ++q;
            }
            return q;
        }
        int depth = 0;
        while (p < end) {
            Tok tk = toks[p].kind;
            if (opens(tk)) ++depth;
            else if (closes(tk) && depth > 0) --depth;
            else if (tk == Tok::Semi && depth == 0) return p + 1;
            ++p;
        }
        return p;
    }

    bool same_tok(const Token& a, const Token& b) const {
        if (a.kind != b.kind) return false;
        switch (a.kind) {
            case Tok::Ident: return a.sym == b.sym;
            case Tok::IntLit: return a.ival == b.ival;
            case Tok::StrLit:
            case Tok::PPNumber: return lx.strings[a.str] == lx.strings[b.str];
            default: return true;
        }
    }

    bool same_range(TokRange a, TokRange b) const {
        if (a.size() != b.size()) return false;
        for (usize i = 0; i < a.size(); ++i)
            if (!same_tok(toks[a.beg + i], toks[b.beg + i])) return false;
        return true;
    }

    TokRange strip_parens(TokRange r) const {
        while (r.size() >= 2 && toks[r.beg].kind == Tok::LParen && toks[r.end - 1].kind == Tok::RParen) {
            if (match_delim(r.beg, r.end, Tok::LParen, Tok::RParen) == r.end) {
                ++r.beg;
                --r.end;
            } else {
                break;
            }
        }
        return r;
    }

    usize find_top_tok(TokRange r, Tok kind) const {
        int depth = 0;
        for (usize i = r.beg; i < r.end; ++i) {
            if (opens(toks[i].kind)) ++depth;
            else if (closes(toks[i].kind) && depth > 0) --depth;
            else if (depth == 0 && toks[i].kind == kind) return i;
        }
        return r.end;
    }

    static bool can_end_expr(Tok t) {
        return t == Tok::Ident || t == Tok::IntLit || t == Tok::FloatLit || t == Tok::CharLit
            || t == Tok::StrLit || t == Tok::PPNumber || t == Tok::RParen || t == Tok::RBrack
            || t == Tok::RBrace || t == Tok::PlusPlus || t == Tok::MinusMinus
            || t == Tok::KwTrue || t == Tok::KwFalse || t == Tok::KwNullptr;
    }

    static int bin_prec(Tok t) {
        switch (t) {
            case Tok::Star:
            case Tok::Slash:
            case Tok::Percent: return 13;
            case Tok::Plus:
            case Tok::Minus: return 12;
            case Tok::Shl:
            case Tok::Shr: return 11;
            case Tok::Lt:
            case Tok::Le:
            case Tok::Gt:
            case Tok::Ge: return 9;
            case Tok::EqEq:
            case Tok::Ne: return 8;
            case Tok::Amp: return 7;
            case Tok::Caret: return 6;
            case Tok::Pipe: return 5;
            case Tok::AmpAmp: return 4;
            case Tok::PipePipe: return 3;
            case Tok::Question:
            case Tok::Colon: return 2;
            case Tok::Comma: return 1;
            default: return 100;
        }
    }

    usize find_matching_open_for_end(TokRange r, Tok open_k, Tok close_k) const {
        if (r.empty() || toks[r.end - 1].kind != close_k) return r.end;
        int depth = 0;
        for (usize i = r.beg; i < r.end; ++i) {
            if (toks[i].kind == open_k) {
                if (depth == 0 && match_delim(i, r.end, open_k, close_k) == r.end) return i;
                ++depth;
            } else if (toks[i].kind == close_k && depth > 0) {
                --depth;
            }
        }
        return r.end;
    }

    ForLoopTok parse_for_loop(usize p, usize end) const {
        ForLoopTok fl;
        if (p + 2 >= end || toks[p].kind != Tok::KwFor || toks[p + 1].kind != Tok::LParen) return fl;
        usize hdr_end = match_delim(p + 1, end, Tok::LParen, Tok::RParen);
        if (hdr_end <= p + 2) return fl;
        TokRange hdr{p + 2, hdr_end - 1};

        usize s1 = find_top_tok(hdr, Tok::Semi);
        if (s1 >= hdr.end) return fl;
        usize s2 = find_top_tok({s1 + 1, hdr.end}, Tok::Semi);
        if (s2 >= hdr.end) return fl;
        TokRange init{hdr.beg, s1}, cond{s1 + 1, s2}, step{s2 + 1, hdr.end};

        // 1. init: [decl_type] var = lo  |  decl_type var{lo}  |  decl_type var(lo)
        usize eq = find_top_tok(init, Tok::Assign);
        if (eq < init.end && eq > init.beg && toks[eq - 1].kind == Tok::Ident) {
            fl.var_sym = toks[eq - 1].sym;
            fl.var_name = String(interner().name(fl.var_sym));
            fl.decl_type = {init.beg, eq - 1};
            fl.lo = {eq + 1, init.end};
            fl.init_kind = 0;
            if (fl.lo.empty()) return fl;
        } else if (usize lb = find_matching_open_for_end(init, Tok::LBrace, Tok::RBrace);
                   lb < init.end && lb >= init.beg + 2 && toks[lb - 1].kind == Tok::Ident) {
            fl.var_sym = toks[lb - 1].sym;
            fl.var_name = String(interner().name(fl.var_sym));
            fl.decl_type = {init.beg, lb - 1};
            fl.lo = {lb + 1, init.end - 1};
            fl.init_kind = 1;
        } else if (usize lp = find_matching_open_for_end(init, Tok::LParen, Tok::RParen);
                   lp < init.end && lp >= init.beg + 2 && toks[lp - 1].kind == Tok::Ident) {
            fl.var_sym = toks[lp - 1].sym;
            fl.var_name = String(interner().name(fl.var_sym));
            fl.decl_type = {init.beg, lp - 1};
            fl.lo = {lp + 1, init.end - 1};
            fl.init_kind = 2;
            if (fl.lo.empty()) return fl;
        } else {
            return fl;
        }

        // 2. cond: var <op> hi (or hi <op> var), skipping template '<'/'>' such as static_cast<int>(10) > i
        cond = strip_parens(cond);
        auto is_var = [&](TokRange r) { return r.size() == 1 && toks[r.beg].kind == Tok::Ident && toks[r.beg].sym == fl.var_sym; };
        int depth = 0;
        bool matched_cond = false;
        for (usize i = cond.beg; i < cond.end; ++i) {
            Tok tk = toks[i].kind;
            if (opens(tk)) ++depth;
            else if (closes(tk) && depth > 0) --depth;
            else if (depth == 0 && (tk == Tok::Lt || tk == Tok::Le || tk == Tok::Gt || tk == Tok::Ge || tk == Tok::Ne)) {
                TokRange clhs = strip_parens({cond.beg, i});
                TokRange crhs = strip_parens({i + 1, cond.end});
                if (is_var(clhs) && !crhs.empty()) {
                    fl.hi = crhs;
                    fl.cmp_code = tk == Tok::Lt ? 0 : tk == Tok::Le ? 1 : tk == Tok::Gt ? 2 : tk == Tok::Ge ? 3 : 4;
                    matched_cond = true;
                    break;
                }
                if (is_var(crhs) && !clhs.empty()) {
                    fl.hi = clhs;
                    fl.cmp_code = tk == Tok::Lt ? 2 : tk == Tok::Le ? 3 : tk == Tok::Gt ? 0 : tk == Tok::Ge ? 1 : 4;
                    matched_cond = true;
                    break;
                }
            }
        }
        if (!matched_cond || fl.hi.empty()) return fl;

        // 3. step: ++v, v++, --v, v--, v += e, v -= e, v = a + b + v - c ...
        step = strip_parens(step);
        if (step.size() == 2 && ((toks[step.beg].kind == Tok::PlusPlus && is_var({step.beg + 1, step.end}))
                                 || (is_var({step.beg, step.beg + 1}) && toks[step.beg + 1].kind == Tok::PlusPlus))) {
            fl.step_const = 1;
        } else if (step.size() == 2
                   && ((toks[step.beg].kind == Tok::MinusMinus && is_var({step.beg + 1, step.end}))
                       || (is_var({step.beg, step.beg + 1}) && toks[step.beg + 1].kind == Tok::MinusMinus))) {
            fl.step_const = -1;
        } else if (usize pe = find_top_tok(step, Tok::PlusEq); pe < step.end && is_var(strip_parens({step.beg, pe}))) {
            TokRange e = strip_parens({pe + 1, step.end});
            if (e.empty()) return fl;
            fl.step_terms.push_back({false, e});
        } else if (usize me = find_top_tok(step, Tok::MinusEq); me < step.end && is_var(strip_parens({step.beg, me}))) {
            TokRange e = strip_parens({me + 1, step.end});
            if (e.empty()) return fl;
            fl.step_terms.push_back({true, e});
        } else if (usize ae = find_top_tok(step, Tok::Assign); ae < step.end && is_var(strip_parens({step.beg, ae}))) {
            TokRange rhs = strip_parens({ae + 1, step.end});
            if (rhs.empty()) return fl;
            // Split top-level binary '+' / '-' additive terms preserving exact signs
            Vec<Pair<bool, TokRange>> terms;
            usize t0 = rhs.beg;
            bool cur_neg = false;
            int d2 = 0;
            for (usize i = rhs.beg; i < rhs.end; ++i) {
                Tok tk = toks[i].kind;
                if (opens(tk)) ++d2;
                else if (closes(tk) && d2 > 0) --d2;
                else if (d2 == 0 && (tk == Tok::Plus || tk == Tok::Minus) && i > t0 && can_end_expr(toks[i - 1].kind)) {
                    TokRange term = strip_parens({t0, i});
                    if (term.empty()) return fl;
                    terms.push_back({cur_neg, term});
                    cur_neg = (tk == Tok::Minus);
                    t0 = i + 1;
                }
            }
            TokRange last_term = strip_parens({t0, rhs.end});
            if (last_term.empty()) return fl;
            terms.push_back({cur_neg, last_term});

            int var_hits = 0;
            for (const auto& [is_neg, tr] : terms) {
                if (is_var(tr)) {
                    if (is_neg) return fl; // e.g. i = 10 - i is not canonical
                    ++var_hits;
                } else {
                    fl.step_terms.push_back({is_neg, tr});
                }
            }
            if (var_hits != 1 || fl.step_terms.empty()) return fl;
        } else {
            return fl;
        }
        if (fl.step_const == 0 && fl.step_terms.empty()) return fl;

        usize body_end = extract_stmt(hdr_end, end);
        fl.body = {hdr_end, body_end};
        fl.end_pos = body_end;
        fl.ok = true;
        return fl;
    }

    void emit_loop_step_expr(const ForLoopTok& fl, SrcLoc loc, Vec<Token>& dst) {
        if (fl.step_const != 0) {
            code(fl.step_const > 0 ? "1L" : "-1L", loc, dst);
        } else if (fl.step_terms.size() == 1) {
            code(fl.step_terms[0].first ? "-(long)(" : "(long)(", loc, dst);
            copy_raw(fl.step_terms[0].second, dst);
            code(")", loc, dst);
        } else {
            code("(0L", loc, dst);
            for (const auto& [is_neg, tr] : fl.step_terms) {
                code(is_neg ? " - (long)(" : " + (long)(", loc, dst);
                copy_raw(tr, dst);
                code(")", loc, dst);
            }
            code(")", loc, dst);
        }
    }

    void emit_for_construct(const Vec<ForLoopTok>& loops, const Clauses& cl, u32 id, bool own_parallel, SrcLoc loc,
                            Vec<Token>& dst) {
        String s = std::to_string(id);
        usize nd = loops.size();
        String n_tot = "__omp_n_" + s;

        code("{ ", loc, dst);
        if (own_parallel && !cl.firstprivates.empty()) {
            code(emit_firstprivate_snapshots(cl, id), loc, dst);
        }
        for (usize d = 0; d < nd; ++d) {
            const ForLoopTok& fl = loops[d];
            String ds = s + "_" + std::to_string(d);
            String lo_v = "__omp_lo_" + ds, hi_v = "__omp_hi_" + ds, st_v = "__omp_st_" + ds, n_v = "__omp_nd_" + ds;
            String vty = "__omp_vty_" + ds;
            if (fl.decl_type.empty()) {
                code("::__warp_omp::remove_cvref_t<decltype(" + fl.var_name + ")> " + lo_v + " = (", loc, dst);
                copy_raw(fl.lo, dst);
                code("); ", loc, dst);
            } else if (fl.init_kind == 1) {
                copy_raw(fl.decl_type, dst);
                code(" " + lo_v + "{", loc, dst);
                copy_raw(fl.lo, dst);
                code("}; ", loc, dst);
            } else if (fl.init_kind == 2) {
                copy_raw(fl.decl_type, dst);
                code(" " + lo_v + "(", loc, dst);
                copy_raw(fl.lo, dst);
                code("); ", loc, dst);
            } else {
                copy_raw(fl.decl_type, dst);
                code(" " + lo_v + " = (", loc, dst);
                copy_raw(fl.lo, dst);
                code("); ", loc, dst);
            }
            code("using " + vty + " = ::__warp_omp::remove_cvref_t<decltype(" + lo_v + ")>; auto " + hi_v + " = (",
                 loc, dst);
            copy_raw(fl.hi, dst);
            code("); long " + st_v + " = ", loc, dst);
            emit_loop_step_expr(fl, loc, dst);
            code("; long " + n_v + " = ::__warp_omp::loop_count<" + std::to_string(fl.cmp_code) + ">(" + lo_v + ", "
                 + hi_v + ", " + st_v + "); ", loc, dst);
        }
        // Compute total iterations & strides for collapse
        if (nd == 1) {
            code("long " + n_tot + " = __omp_nd_" + s + "_0; ", loc, dst);
        } else {
            code("long __omp_str_" + s + "_" + std::to_string(nd - 1) + " = 1; ", loc, dst);
            for (usize d = nd - 1; d > 0; --d) {
                code("long __omp_str_" + s + "_" + std::to_string(d - 1) + " = __omp_str_" + s + "_" + std::to_string(d)
                     + " * __omp_nd_" + s + "_" + std::to_string(d) + "; ", loc, dst);
            }
            code("long " + n_tot + " = __omp_str_" + s + "_0 * __omp_nd_" + s + "_0; ", loc, dst);
        }

        // Pre-rewrite innermost loop body into a token vector once
        Vec<Token> body_toks;
        rewrite_range(loops.back().body.beg, loops.back().body.end, body_toks);

        auto emit_loop_var = [&](const ForLoopTok& fl, const String& ds, const String& idx_var) {
            String vty = "__omp_vty_" + ds;
            String adv = "::__warp_omp::loop_advance(__omp_lo_" + ds + ", " + idx_var + ", __omp_st_" + ds + ")";
            if (fl.decl_type.empty() && in_name_list(cl.lastprivates, fl.var_name)) {
                code(fl.var_name + " = " + adv + "; ", loc, dst);
            } else {
                code(vty + " " + fl.var_name + " = " + adv + "; (void)" + fl.var_name + "; ", loc, dst);
            }
        };

        auto emit_iter_body = [&](const String& k_var) {
            if (nd == 1) {
                emit_loop_var(loops[0], s + "_0", k_var);
            } else {
                String rem_v = "__omp_crem_" + s;
                code("long " + rem_v + " = " + k_var + "; ", loc, dst);
                for (usize d = 0; d < nd; ++d) {
                    String ds = s + "_" + std::to_string(d);
                    String kd = "__omp_kd_" + ds;
                    if (d + 1 < nd) {
                        code("long " + kd + " = " + rem_v + " / __omp_str_" + ds + "; " + rem_v + " %= __omp_str_" + ds
                             + "; ", loc, dst);
                    } else {
                        code("long " + kd + " = " + rem_v + "; ", loc, dst);
                    }
                    emit_loop_var(loops[d], ds, kd);
                }
            }
            if (!cl.lastprivates.empty()) {
                code("auto __omp_lpg_" + s + " = ::__warp_omp::make_scope_exit(" + k_var + " == " + n_tot
                     + " - 1, [&]() { " + emit_lastprivate_copyback(cl, id) + " }); ", loc, dst);
            }
            dst.insert(dst.end(), body_toks.begin(), body_toks.end());
        };

        auto emit_workshare = [&] {
            code(emit_private_decls(cl, id, own_parallel), loc, dst);
            if (!own_parallel && has_fp_lp_overlap(cl)) {
                code("::__warp_omp_barrier(); ", loc, dst);
            }
            code(emit_red_prolog(cl, id), loc, dst);
            String k_var = "__omp_k_" + s;
            String chunk_expr = cl.sched_chunk.empty() ? "1L" : ("(long)(" + cl.sched_chunk + ")");

            if (cl.sched_kind == "runtime") {
                // Unified loop with NO lambda so `continue;` works natively inside the loop body
                code("int __omp_rk_" + s + " = 1; long __omp_rc_" + s
                     + " = 0; ::__warp_omp_get_runtime_sched(&__omp_rk_" + s + ", &__omp_rc_" + s + "); "
                     + "long* __omp_ctr_" + s + " = (__omp_rk_" + s + " == 2 || __omp_rk_" + s
                     + " == 3) ? ::__warp_omp_work_slot() : nullptr; long __omp_rstep_" + s + " = 0; for (;;) { "
                     + "long __omp_k0_" + s + " = 0, __omp_k1_" + s + " = 0; "
                     + "if (__omp_rk_" + s + " == 2 || __omp_rk_" + s + " == 3) { "
                     + "long __omp_ch_" + s + " = __omp_rc_" + s + " > 0 ? __omp_rc_" + s + " : 1L; "
                     + "__omp_k0_" + s + " = ::__warp_omp_sched_next_range(__omp_ctr_" + s + ", " + n_tot
                     + ", __omp_ch_" + s + ", __omp_rk_" + s + " == 3 ? 1 : 0, __omp_nth, &__omp_k1_" + s + "); "
                     + "if (__omp_k0_" + s + " >= " + n_tot + ") break; } "
                     + "else if (__omp_rc_" + s + " > 0) { "
                     + "long __omp_ch_" + s + " = __omp_rc_" + s + "; "
                     + "long __omp_blk_" + s + " = __omp_rstep_" + s + " * (long)__omp_nth + (long)__omp_tid; "
                     + "if (" + n_tot + " <= 0 || __omp_blk_" + s + " > (" + n_tot + " - 1) / __omp_ch_" + s
                     + ") break; __omp_k0_" + s + " = __omp_blk_" + s + " * __omp_ch_" + s + "; "
                     + "long __omp_rem_" + s + " = " + n_tot + " - __omp_k0_" + s + "; "
                     + "__omp_k1_" + s + " = __omp_ch_" + s + " >= __omp_rem_" + s + " ? " + n_tot + " : (__omp_k0_"
                     + s + " + __omp_ch_" + s + "); ++__omp_rstep_" + s + "; } "
                     + "else { if (__omp_rstep_" + s + " > 0) break; ++__omp_rstep_" + s + "; "
                     + "long __omp_base_" + s + " = " + n_tot + " / __omp_nth; long __omp_rem_" + s + " = " + n_tot
                     + " % __omp_nth; __omp_k0_" + s + " = (long)__omp_tid * __omp_base_" + s
                     + " + ((long)__omp_tid < __omp_rem_" + s + " ? (long)__omp_tid : __omp_rem_" + s + "); "
                     + "__omp_k1_" + s + " = __omp_k0_" + s + " + __omp_base_" + s
                     + " + ((long)__omp_tid < __omp_rem_" + s + " ? 1L : 0L); if (__omp_k0_" + s + " >= __omp_k1_"
                     + s + ") break; } "
                     + "for (long " + k_var + " = __omp_k0_" + s + "; " + k_var + " < __omp_k1_" + s + "; ++" + k_var
                     + ") { ", loc, dst);
                emit_iter_body(k_var);
                code(" } } ", loc, dst);
            } else if (cl.sched_kind == "dynamic" || cl.sched_kind == "guided") {
                bool guided = cl.sched_kind == "guided";
                code("long* __omp_ctr_" + s + " = ::__warp_omp_work_slot(); long __omp_ch_" + s + " = " + chunk_expr
                     + "; if (__omp_ch_" + s + " < 1) __omp_ch_" + s + " = 1; for (;;) { long __omp_k1_" + s
                     + " = 0; long __omp_k0_" + s + " = ::__warp_omp_sched_next_range(__omp_ctr_" + s + ", " + n_tot
                     + ", __omp_ch_" + s + ", " + (guided ? "1" : "0") + ", __omp_nth, &__omp_k1_" + s + "); if (__omp_k0_"
                     + s + " >= " + n_tot + ") break; for (long " + k_var + " = __omp_k0_" + s + "; " + k_var
                     + " < __omp_k1_" + s + "; ++" + k_var + ") { ", loc, dst);
                emit_iter_body(k_var);
                code(" } } ", loc, dst);
            } else if (!cl.sched_chunk.empty()) {
                code("long __omp_ch_" + s + " = " + chunk_expr + "; if (__omp_ch_" + s + " < 1) __omp_ch_" + s
                     + " = 1; for (long __omp_rstep_" + s + " = 0; ; ++__omp_rstep_" + s + ") { long __omp_blk_" + s
                     + " = __omp_rstep_" + s + " * (long)__omp_nth + (long)__omp_tid; if (" + n_tot
                     + " <= 0 || __omp_blk_" + s + " > (" + n_tot + " - 1) / __omp_ch_" + s
                     + ") break; long __omp_b_" + s + " = __omp_blk_" + s + " * __omp_ch_" + s
                     + "; long __omp_rem_" + s + " = " + n_tot + " - __omp_b_" + s + "; long __omp_k1_" + s
                     + " = __omp_ch_" + s + " >= __omp_rem_" + s + " ? " + n_tot + " : (__omp_b_" + s + " + __omp_ch_"
                     + s + "); for (long " + k_var + " = __omp_b_" + s + "; " + k_var + " < __omp_k1_" + s + "; ++"
                     + k_var + ") { ", loc, dst);
                emit_iter_body(k_var);
                code(" } } ", loc, dst);
            } else {
                code("long __omp_base_" + s + " = " + n_tot + " / __omp_nth; long __omp_rem_" + s + " = " + n_tot
                     + " % __omp_nth; long __omp_beg_" + s + " = (long)__omp_tid * __omp_base_" + s
                     + " + ((long)__omp_tid < __omp_rem_" + s + " ? (long)__omp_tid : __omp_rem_" + s
                     + "); long __omp_end_" + s + " = __omp_beg_" + s + " + __omp_base_" + s
                     + " + ((long)__omp_tid < __omp_rem_" + s + " ? 1L : 0L); for (long " + k_var + " = __omp_beg_" + s
                     + "; " + k_var + " < __omp_end_" + s + "; ++" + k_var + ") { ", loc, dst);
                emit_iter_body(k_var);
                code(" } ", loc, dst);
            }
            code(emit_red_epilog(cl, id), loc, dst);
        };

        if (own_parallel) {
            String req = cl.num_threads.empty() ? "0" : ("(int)(" + cl.num_threads + ")");
            if (!cl.if_cond.empty()) req = "((" + cl.if_cond + ") ? (" + req + ") : 1)";
            code("::__warp_omp::run_parallel(" + req + ", [&](int __omp_tid, int __omp_nth) { (void)__omp_tid; (void)__omp_nth; ",
                 loc, dst);
            emit_workshare();
            code(" }); ", loc, dst);
        } else {
            code("{ int __omp_tid = ::omp_get_thread_num(); int __omp_nth = ::omp_get_num_threads(); (void)__omp_tid; (void)__omp_nth; ",
                 loc, dst);
            emit_workshare();
            code(" } ", loc, dst);
            if (!cl.nowait) code("::__warp_omp_barrier(); ", loc, dst);
        }
        code("}", loc, dst);
    }

    static int compound_op_code(Tok t) {
        switch (t) {
            case Tok::PlusEq: return 0;
            case Tok::MinusEq: return 1;
            case Tok::StarEq: return 2;
            case Tok::SlashEq: return 3;
            case Tok::AmpEq: return 4;
            case Tok::PipeEq: return 5;
            case Tok::CaretEq: return 6;
            case Tok::ShlEq: return 7;
            case Tok::ShrEq: return 8;
            default: return -1;
        }
    }

    static int bin_op_code(Tok t) {
        switch (t) {
            case Tok::Plus: return 0;
            case Tok::Minus: return 1;
            case Tok::Star: return 2;
            case Tok::Slash: return 3;
            case Tok::Amp: return 4;
            case Tok::Pipe: return 5;
            case Tok::Caret: return 6;
            case Tok::Shl: return 7;
            case Tok::Shr: return 8;
            default: return -1;
        }
    }

    struct AtomicUpdate {
        TokRange x;
        TokRange rhs;
        i32 op = -1;
        i32 const_rhs = 0; // 1 for ++/--
        bool ok = false;
        bool is_postfix = false;
        bool is_cas_expr = false;
        u8 pad_ = 0;
    };

    bool range_contains_lval(TokRange rhs, TokRange lhs) const {
        if (lhs.empty() || rhs.size() < lhs.size()) return false;
        for (usize i = rhs.beg; i + lhs.size() <= rhs.end; ++i) {
            bool member_ctx = (i > rhs.beg) && (toks[i - 1].kind == Tok::Dot || toks[i - 1].kind == Tok::Arrow
                                                || toks[i - 1].kind == Tok::ColonColon);
            if (!member_ctx && same_range({i, i + lhs.size()}, lhs)) {
                if (lhs.size() == 1 && toks[lhs.beg].kind == Tok::Ident && i + 1 < rhs.end
                    && toks[i + 1].kind == Tok::LParen)
                    continue;
                return true;
            }
        }
        return false;
    }

    AtomicUpdate parse_atomic_update(TokRange expr) const {
        AtomicUpdate u;
        expr = strip_parens(expr);
        if (expr.empty()) return u;
        // ++x / --x
        if (toks[expr.beg].kind == Tok::PlusPlus || toks[expr.beg].kind == Tok::MinusMinus) {
            u.op = toks[expr.beg].kind == Tok::PlusPlus ? 0 : 1;
            u.x = strip_parens({expr.beg + 1, expr.end});
            u.const_rhs = 1;
            u.is_postfix = false;
            u.ok = !u.x.empty();
            return u;
        }
        // x++ / x--
        if (toks[expr.end - 1].kind == Tok::PlusPlus || toks[expr.end - 1].kind == Tok::MinusMinus) {
            u.op = toks[expr.end - 1].kind == Tok::PlusPlus ? 0 : 1;
            u.x = strip_parens({expr.beg, expr.end - 1});
            u.const_rhs = 1;
            u.is_postfix = true;
            u.ok = !u.x.empty();
            return u;
        }
        // x op= rhs
        int depth = 0;
        for (usize i = expr.beg; i < expr.end; ++i) {
            if (opens(toks[i].kind)) ++depth;
            else if (closes(toks[i].kind) && depth > 0) --depth;
            else if (depth == 0) {
                int c = compound_op_code(toks[i].kind);
                if (c >= 0) {
                    u.op = c;
                    u.x = strip_parens({expr.beg, i});
                    u.rhs = {i + 1, expr.end};
                    u.ok = !u.x.empty() && !u.rhs.empty();
                    return u;
                }
            }
        }
        // x = rhs: find the rightmost lowest-precedence top-level binary operator for exact C++ precedence
        usize eq = find_top_tok(expr, Tok::Assign);
        if (eq < expr.end) {
            TokRange lhs = strip_parens({expr.beg, eq});
            TokRange rhs = strip_parens({eq + 1, expr.end});
            if (lhs.empty() || rhs.empty()) return u;
            int d2 = 0;
            int min_prec = 100;
            usize min_pos = rhs.end;
            for (usize i = rhs.beg; i < rhs.end; ++i) {
                if (opens(toks[i].kind)) ++d2;
                else if (closes(toks[i].kind) && d2 > 0) --d2;
                else if (d2 == 0 && i > rhs.beg && can_end_expr(toks[i - 1].kind)) {
                    int pr = bin_prec(toks[i].kind);
                    if (pr < 100 && pr <= min_prec) {
                        min_prec = pr;
                        min_pos = i;
                    }
                }
            }
            if (min_pos < rhs.end) {
                int b = bin_op_code(toks[min_pos].kind);
                if (b >= 0) {
                    TokRange a = strip_parens({rhs.beg, min_pos});
                    TokRange c = strip_parens({min_pos + 1, rhs.end});
                    if (same_range(a, lhs) && !c.empty()) {
                        u.op = b;
                        u.x = lhs;
                        u.rhs = c;
                        u.ok = true;
                        return u;
                    }
                    if (same_range(c, lhs) && !a.empty()) {
                        if (b == 0 || b == 2 || b == 4 || b == 5 || b == 6) u.op = b;
                        else if (b == 1) u.op = 9; // rsub: a - x
                        else if (b == 3) u.op = 10; // rdiv: a / x
                        else b = -1;
                        if (b >= 0) {
                            u.x = lhs;
                            u.rhs = a;
                            u.ok = true;
                            return u;
                        }
                    }
                }
            }
            // Precedence-exact CAS fallback for multi-op expressions like `x = x - 3 - 2` or `x = x * 2 + 1`
            if (range_contains_lval(rhs, lhs)) {
                u.x = lhs;
                u.rhs = rhs;
                u.is_cas_expr = true;
                u.ok = true;
                return u;
            }
        }
        return u;
    }

    void emit_atomic_rmw_call(const AtomicUpdate& u, bool ret_new, i32 order, SrcLoc loc, Vec<Token>& dst) {
        if (u.is_cas_expr) {
            code("::__warp_omp::atomic_cas_op(", loc, dst);
            copy_raw(u.x, dst);
            code(", [&](::__warp_omp::remove_cvref_t<decltype(", loc, dst);
            copy_raw(u.x, dst);
            code(")> __omp_old) { return (", loc, dst);
            for (usize i = u.rhs.beg; i < u.rhs.end;) {
                bool member_ctx = (i > u.rhs.beg) && (toks[i - 1].kind == Tok::Dot || toks[i - 1].kind == Tok::Arrow
                                                      || toks[i - 1].kind == Tok::ColonColon);
                bool fn_call = u.x.size() == 1 && toks[u.x.beg].kind == Tok::Ident && i + 1 < u.rhs.end
                    && toks[i + 1].kind == Tok::LParen;
                if (!member_ctx && !fn_call && i + u.x.size() <= u.rhs.end && same_range({i, i + u.x.size()}, u.x)) {
                    code("__omp_old", loc, dst);
                    i += u.x.size();
                } else {
                    dst.push_back(toks[i++]);
                }
            }
            code("); }, " + String(ret_new ? "true" : "false") + ", " + std::to_string(order) + ")", loc, dst);
            return;
        }
        code("::__warp_omp::atomic_rmw<" + std::to_string(u.op) + ", " + (ret_new ? "true" : "false") + ">(", loc, dst);
        copy_raw(u.x, dst);
        code(", ", loc, dst);
        if (u.const_rhs != 0) code("1", loc, dst);
        else {
            code("(", loc, dst);
            copy_raw(u.rhs, dst);
            code(")", loc, dst);
        }
        code(", " + std::to_string(order) + ")", loc, dst);
    }

    bool emit_atomic_stmt(TokRange stmt, const Clauses& cl, SrcLoc loc, Vec<Token>& dst) {
        String ord_s = std::to_string(cl.atomic_order);
        // Compound 2-statement capture block: { s1; s2; }
        if (cl.atomic_kind == 3 && stmt.size() >= 4 && toks[stmt.beg].kind == Tok::LBrace
            && toks[stmt.end - 1].kind == Tok::RBrace) {
            TokRange inner{stmt.beg + 1, stmt.end - 1};
            usize sc1 = find_top_tok(inner, Tok::Semi);
            if (sc1 < inner.end) {
                usize sc2 = find_top_tok({sc1 + 1, inner.end}, Tok::Semi);
                if (sc2 < inner.end && sc2 + 1 == inner.end) {
                    TokRange s1 = strip_parens({inner.beg, sc1});
                    TokRange s2 = strip_parens({sc1 + 1, sc2});
                    // Case 1: { v = x; x op= e; } or { v = x; x = e; }
                    if (usize eq1 = find_top_tok(s1, Tok::Assign); eq1 < s1.end) {
                        TokRange v = strip_parens({s1.beg, eq1});
                        TokRange x = strip_parens({eq1 + 1, s1.end});
                        AtomicUpdate u = parse_atomic_update(s2);
                        if (u.ok && same_range(u.x, x)) {
                            copy_raw(v, dst);
                            code(" = ", loc, dst);
                            emit_atomic_rmw_call(u, false, cl.atomic_order, loc, dst);
                            code(";", loc, dst);
                            return true;
                        }
                        if (usize eq2 = find_top_tok(s2, Tok::Assign); eq2 < s2.end
                            && same_range(strip_parens({s2.beg, eq2}), x)) {
                            copy_raw(v, dst);
                            code(" = ::__warp_omp::atomic_exchange(", loc, dst);
                            copy_raw(x, dst);
                            code(", (", loc, dst);
                            copy_raw({eq2 + 1, s2.end}, dst);
                            code("), " + ord_s + ");", loc, dst);
                            return true;
                        }
                    }
                    // Case 2: { x op= e; v = x; }
                    if (usize eq2 = find_top_tok(s2, Tok::Assign); eq2 < s2.end) {
                        TokRange v = strip_parens({s2.beg, eq2});
                        TokRange x = strip_parens({eq2 + 1, s2.end});
                        AtomicUpdate u = parse_atomic_update(s1);
                        if (u.ok && same_range(u.x, x)) {
                            copy_raw(v, dst);
                            code(" = ", loc, dst);
                            emit_atomic_rmw_call(u, true, cl.atomic_order, loc, dst);
                            code(";", loc, dst);
                            return true;
                        }
                    }
                }
            }
            return false;
        }

        if (stmt.size() < 2 || toks[stmt.end - 1].kind != Tok::Semi) return false;
        TokRange expr = strip_parens({stmt.beg, stmt.end - 1});

        if (cl.atomic_kind == 1) { // read: v = x;
            usize eq = find_top_tok(expr, Tok::Assign);
            if (eq >= expr.end) return false;
            copy_raw({expr.beg, eq}, dst);
            code(" = ::__warp_omp::atomic_read(", loc, dst);
            copy_raw({eq + 1, expr.end}, dst);
            code(", " + ord_s + ");", loc, dst);
            return true;
        }
        if (cl.atomic_kind == 2) { // write: x = expr;
            usize eq = find_top_tok(expr, Tok::Assign);
            if (eq >= expr.end) return false;
            code("::__warp_omp::atomic_write(", loc, dst);
            copy_raw({expr.beg, eq}, dst);
            code(", (", loc, dst);
            copy_raw({eq + 1, expr.end}, dst);
            code("), " + ord_s + ");", loc, dst);
            return true;
        }
        if (cl.atomic_kind == 3) { // capture single stmt: v = x++; v = ++x; v = (x += e);
            usize eq = find_top_tok(expr, Tok::Assign);
            if (eq >= expr.end) return false;
            TokRange v = strip_parens({expr.beg, eq});
            TokRange rhs = strip_parens({eq + 1, expr.end});
            AtomicUpdate u = parse_atomic_update(rhs);
            if (!u.ok) return false;
            copy_raw(v, dst);
            code(" = ", loc, dst);
            emit_atomic_rmw_call(u, !u.is_postfix, cl.atomic_order, loc, dst);
            code(";", loc, dst);
            return true;
        }
        // update (default)
        AtomicUpdate u = parse_atomic_update(expr);
        if (!u.ok) return false;
        code("(void)", loc, dst);
        emit_atomic_rmw_call(u, false, cl.atomic_order, loc, dst);
        code(";", loc, dst);
        return true;
    }

    void emit_sections_construct(TokRange blk, const Clauses& cl, u32 id, bool own_parallel, SrcLoc loc,
                                 Vec<Token>& dst) {
        String s = std::to_string(id);
        Vec<TokRange> secs;
        if (blk.size() >= 2 && toks[blk.beg].kind == Tok::LBrace && toks[blk.end - 1].kind == Tok::RBrace) {
            usize p = blk.beg + 1, end = blk.end - 1;
            usize cur_beg = p;
            bool has_any = false;
            while (p < end) {
                StringView pay;
                if (is_omp_pragma(p, end, &pay)) {
                    String t = trim(pay);
                    if (t == "section" || t.starts_with("section ") || t.starts_with("section\t")) {
                        if (has_any && cur_beg < p) secs.push_back({cur_beg, p});
                        p += 4;
                        cur_beg = p;
                        has_any = true;
                        continue;
                    }
                }
                usize nxt = extract_stmt(p, end);
                if (nxt <= p) ++p;
                else {
                    if (!has_any) { cur_beg = p; has_any = true; }
                    p = nxt;
                }
            }
            if (has_any && cur_beg < end) secs.push_back({cur_beg, end});
        } else {
            secs.push_back(blk);
        }

        auto emit_dispatch = [&] {
            code(emit_private_decls(cl, id, own_parallel), loc, dst);
            if (!own_parallel && has_fp_lp_overlap(cl)) {
                code("::__warp_omp_barrier(); ", loc, dst);
            }
            code(emit_red_prolog(cl, id), loc, dst);
            code("long* __omp_sctr_" + s + " = ::__warp_omp_work_slot(); for (;;) { long __omp_si_" + s
                 + " = ::__warp_omp_sched_next(__omp_sctr_" + s + ", " + std::to_string(secs.size())
                 + "L, 1L, 0, __omp_nth); if (__omp_si_" + s + " >= " + std::to_string(secs.size())
                 + "L) break; switch (__omp_si_" + s + ") { ", loc, dst);
            for (usize idx = 0; idx < secs.size(); ++idx) {
                code("case " + std::to_string(idx) + "L: { ", loc, dst);
                if (idx + 1 == secs.size() && !cl.lastprivates.empty()) {
                    code("auto __omp_slpg_" + s + " = ::__warp_omp::make_scope_exit(true, [&]() { "
                         + emit_lastprivate_copyback(cl, id) + " }); ", loc, dst);
                }
                rewrite_range(secs[idx].beg, secs[idx].end, dst);
                code(" } break; ", loc, dst);
            }
            code("default: break; } } ", loc, dst);
            code(emit_red_epilog(cl, id), loc, dst);
        };

        if (own_parallel) {
            String req = cl.num_threads.empty() ? "0" : ("(int)(" + cl.num_threads + ")");
            if (!cl.if_cond.empty()) req = "((" + cl.if_cond + ") ? (" + req + ") : 1)";
            code("{ " + emit_firstprivate_snapshots(cl, id) + "::__warp_omp::run_parallel(" + req
                 + ", [&](int __omp_tid, int __omp_nth) { (void)__omp_tid; (void)__omp_nth; ", loc, dst);
            emit_dispatch();
            code(" }); }", loc, dst);
        } else {
            code("{ int __omp_tid = ::omp_get_thread_num(); int __omp_nth = ::omp_get_num_threads(); (void)__omp_tid; (void)__omp_nth; ",
                 loc, dst);
            emit_dispatch();
            code(" }", loc, dst);
            if (!cl.nowait) code(" ::__warp_omp_barrier();", loc, dst);
        }
    }

    void rewrite_range(usize from, usize to, Vec<Token>& dst) {
        usize k = from;
        while (k < to) {
            StringView payload;
            if (!is_omp_pragma(k, to, &payload)) {
                dst.push_back(toks[k++]);
                continue;
            }
            SrcLoc loc = toks[k].loc();
            k += 4; // consume _Pragma ( "omp ..." )

            String rest = trim(payload);
            auto pop_word = [&]() -> String {
                usize a = 0;
                while (a < rest.size() && (rest[a] == ' ' || rest[a] == '\t')) ++a;
                usize b = a;
                while (b < rest.size() && is_ident_char(rest[b])) ++b;
                String w = rest.substr(a, b - a);
                rest = trim(StringView(rest).substr(b));
                return w;
            };
            String d1 = pop_word();
            String d2;
            if (d1 == "parallel") {
                StringView rv(rest);
                if (rv.starts_with("for") && (rv.size() == 3 || !is_ident_char(rv[3]))) {
                    d2 = pop_word();
                    if (StringView(rest).starts_with("simd") && (rest.size() == 4 || !is_ident_char(rest[4])))
                        (void)pop_word();
                } else if (rv.starts_with("sections") && (rv.size() == 8 || !is_ident_char(rv[8]))) {
                    d2 = pop_word();
                }
            } else if (d1 == "for") {
                if (StringView(rest).starts_with("simd") && (rest.size() == 4 || !is_ident_char(rest[4])))
                    (void)pop_word();
            }

            u32 id = ++next_id;
            Clauses cl = parse_clauses(rest, d1 == "critical", d1 == "atomic");

            if (d1 == "barrier" || d1 == "taskwait") {
                code("::__warp_omp_barrier();", loc, dst);
                continue;
            }
            if (d1 == "flush") {
                code("__atomic_thread_fence(5);", loc, dst);
                continue;
            }
            if (d1 == "simd" || d1 == "section") {
                continue;
            }
            if ((d1 == "parallel" && d2 == "for") || d1 == "for") {
                Vec<ForLoopTok> loops;
                usize cur = k;
                usize end_bound = to;
                ForLoopTok first = parse_for_loop(cur, end_bound);
                if (!first.ok) {
                    fatal(loc, "unsupported or non-canonical loop following '#pragma omp %s'",
                          d1 == "parallel" ? "parallel for" : "for");
                }
                usize outer_end = first.end_pos;
                loops.push_back(first);
                for (i32 c = 1; c < cl.collapse; ++c) {
                    TokRange b = loops.back().body;
                    // Unwrap optional braces around a single nested for-loop
                    if (b.size() >= 2 && toks[b.beg].kind == Tok::LBrace && toks[b.end - 1].kind == Tok::RBrace) {
                        b.beg += 1;
                        b.end -= 1;
                    }
                    ForLoopTok inner = parse_for_loop(b.beg, b.end);
                    if (!inner.ok || inner.end_pos != b.end) {
                        fatal(loc, "'#pragma omp %s collapse(%d)' requires %d perfectly nested canonical for-loops",
                              d1 == "parallel" ? "parallel for" : "for", int(cl.collapse), int(cl.collapse));
                    }
                    loops.push_back(inner);
                }
                emit_for_construct(loops, cl, id, d1 == "parallel", loc, dst);
                k = outer_end;
                continue;
            }
            if ((d1 == "parallel" && d2 == "sections") || d1 == "sections") {
                usize b1 = extract_stmt(k, to);
                emit_sections_construct({k, b1}, cl, id, d1 == "parallel", loc, dst);
                k = b1;
                continue;
            }
            if (d1 == "parallel" && d2.empty()) {
                usize b1 = extract_stmt(k, to);
                String req = cl.num_threads.empty() ? "0" : ("(int)(" + cl.num_threads + ")");
                if (!cl.if_cond.empty()) req = "((" + cl.if_cond + ") ? (" + req + ") : 1)";
                code("{ " + emit_firstprivate_snapshots(cl, id) + "::__warp_omp::run_parallel(" + req
                     + ", [&](int __omp_tid, int __omp_nth) { (void)__omp_tid; (void)__omp_nth; "
                     + emit_private_decls(cl, id, true) + emit_red_prolog(cl, id), loc, dst);
                rewrite_range(k, b1, dst);
                code(" " + emit_red_epilog(cl, id) + " }); }", loc, dst);
                k = b1;
                continue;
            }
            if (d1 == "critical") {
                usize b1 = extract_stmt(k, to);
                if (cl.crit_name.empty()) {
                    code("{ ::__warp_omp::critical_guard __omp_cg_" + std::to_string(id) + "(0); ", loc, dst);
                } else {
                    String esc;
                    for (char c : cl.crit_name) {
                        if (c == '\\' || c == '"') esc.push_back('\\');
                        esc.push_back(c);
                    }
                    code("{ ::__warp_omp::named_critical_guard __omp_cg_" + std::to_string(id) + "(\"" + esc + "\"); ",
                         loc, dst);
                }
                rewrite_range(k, b1, dst);
                code(" }", loc, dst);
                k = b1;
                continue;
            }
            if (d1 == "atomic") {
                usize b1 = extract_stmt(k, to);
                if (!emit_atomic_stmt({k, b1}, cl, loc, dst)) {
                    code("{ ::__warp_omp::critical_guard __omp_ag_" + std::to_string(id) + "(62); ", loc, dst);
                    rewrite_range(k, b1, dst);
                    code(" }", loc, dst);
                }
                k = b1;
                continue;
            }
            if (d1 == "single") {
                usize b1 = extract_stmt(k, to);
                code("{ if (::__warp_omp_single()) { " + emit_private_decls(cl, id), loc, dst);
                rewrite_range(k, b1, dst);
                code(" } ", loc, dst);
                if (!cl.nowait) code("::__warp_omp_barrier(); ", loc, dst);
                code("}", loc, dst);
                k = b1;
                continue;
            }
            if (d1 == "master" || d1 == "masked") {
                usize b1 = extract_stmt(k, to);
                code("{ if (::omp_get_thread_num() == 0) { ", loc, dst);
                rewrite_range(k, b1, dst);
                code(" } }", loc, dst);
                k = b1;
                continue;
            }
            if (d1 == "task") {
                usize b1 = extract_stmt(k, to);
                code("{ " + emit_private_decls(cl, id), loc, dst);
                rewrite_range(k, b1, dst);
                code(" }", loc, dst);
                k = b1;
                continue;
            }
        }
    }
};

} // namespace detail

inline void rewrite_tokens(LexResult& lx, usize base) {
    if (base >= lx.tokens.size()) return;
    static const u32 sym_pragma = interner().intern("_Pragma");
    bool any = false;
    for (usize k = base; k + 3 < lx.tokens.size(); ++k) {
        const Token& t = lx.tokens[k];
        if (t.kind == Tok::Ident && t.sym == sym_pragma && lx.tokens[k + 1].kind == Tok::LParen
            && lx.tokens[k + 2].kind == Tok::StrLit && lx.tokens[k + 3].kind == Tok::RParen) {
            StringView s = lx.strings[lx.tokens[k + 2].str];
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
            if (s.starts_with("omp") && (s.size() == 3 || s[3] == ' ' || s[3] == '\t')) {
                any = true;
                break;
            }
        }
    }
    if (!any) return;
    if (!lex_options.cxx)
        fatal("#pragma omp directives require C++ mode (-x c++ or a .cpp source file) in warpcc");

    Vec<Token> src(lx.tokens.begin() + base, lx.tokens.end());
    Vec<Token> res;
    res.reserve(src.size() + 256);
    detail::Rewriter rw{lx, src, sym_pragma, 0};
    rw.rewrite_range(0, src.size(), res);
    lx.tokens.resize(base);
    lx.tokens.insert(lx.tokens.end(), res.begin(), res.end());
    lx.pasted_name = true;
}

} // namespace Ftl::Omp
