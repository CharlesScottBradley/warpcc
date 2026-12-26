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
        if (s[p] == '(' || s[p] == '[' || s[p] == '<') ++depth;
        else if (s[p] == ')' || s[p] == ']' || s[p] == '>') --depth;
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

inline u32 hash_slot(StringView name) {
    u32 h = 2166136261u;
    for (char c : name) h = (h ^ u8(c)) * 16777619u;
    return h % 60u;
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

inline String emit_private_decls(const Clauses& cl, u32 id) {
    String out;
    String sid = std::to_string(id);
    auto in_list = [](const Vec<String>& v, const String& s) {
        for (const String& x : v) if (x == s) return true;
        return false;
    };
    for (usize k = 0; k < cl.privates.size(); ++k) {
        const String& v = cl.privates[k];
        String tag = "__omp_p" + sid + "_" + std::to_string(k);
        out += "auto " + tag + " = " + v + "; decltype(" + tag + ") " + v + "{}; (void)" + tag + "; ";
    }
    for (usize k = 0; k < cl.firstprivates.size(); ++k) {
        const String& v = cl.firstprivates[k];
        String suf = sid + "_" + std::to_string(k);
        if (in_list(cl.lastprivates, v)) {
            out += "auto& __omp_lpo_" + sid + "_" + v + " = " + v + "; ";
        }
        String tag = "__omp_fp" + suf;
        out += "auto " + tag + " = " + v + "; auto " + v + " = " + tag + "; ";
    }
    for (usize k = 0; k < cl.lastprivates.size(); ++k) {
        const String& v = cl.lastprivates[k];
        if (in_list(cl.firstprivates, v)) continue;
        String suf = sid + "_" + std::to_string(k);
        out += "auto& __omp_lpo_" + sid + "_" + v + " = " + v + "; auto __omp_lpt_" + suf + " = __omp_lpo_" + sid + "_"
            + v + "; decltype(__omp_lpt_" + suf + ") " + v + "{}; (void)__omp_lpt_" + suf + "; ";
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
        String tmp = "__omp_rt_" + suf;
        String ty = "__omp_rty_" + suf;
        out += "auto& " + orig + " = " + r.var + "; auto " + tmp + " = " + orig + "; using " + ty + " = decltype("
            + tmp + "); (void)" + tmp + "; " + ty + " " + r.var + " = " + red_identity_expr(r.op, ty) + "; ";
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
    TokRange step_expr;
    TokRange body;
    String var_name;
    String cmp;
    usize end_pos = 0;
    u32 var_sym = 0;
    i32 step_const = 0; // +1 or -1 when step_expr is empty
    bool step_neg = false;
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
        StringView inner_omp;
        if (is_omp_pragma(p, end, &inner_omp)) {
            if (is_standalone_dir(inner_omp)) return p + 4;
            return extract_stmt(p + 4, end);
        }
        Tok k = toks[p].kind;
        if (k == Tok::LBrace) return match_delim(p, end, Tok::LBrace, Tok::RBrace);
        if (k == Tok::KwFor || k == Tok::KwWhile || k == Tok::KwSwitch || k == Tok::KwIf) {
            if (p + 1 < end && toks[p + 1].kind == Tok::LParen) {
                usize q = match_delim(p + 1, end, Tok::LParen, Tok::RParen);
                q = extract_stmt(q, end);
                if (k == Tok::KwIf && q < end && toks[q].kind == Tok::KwElse) q = extract_stmt(q + 1, end);
                return q;
            }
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

        // 1. init: [decl_type] var = lo
        usize eq = find_top_tok(init, Tok::Assign);
        if (eq >= init.end || eq == init.beg || toks[eq - 1].kind != Tok::Ident) return fl;
        fl.var_sym = toks[eq - 1].sym;
        fl.var_name = String(interner().name(fl.var_sym));
        fl.decl_type = {init.beg, eq - 1};
        fl.lo = {eq + 1, init.end};
        if (fl.lo.empty()) return fl;

        // 2. cond: var <op> hi (or hi <op> var)
        int depth = 0;
        usize op_at = cond.end;
        for (usize i = cond.beg; i < cond.end; ++i) {
            Tok tk = toks[i].kind;
            if (opens(tk)) ++depth;
            else if (closes(tk) && depth > 0) --depth;
            else if (depth == 0 && (tk == Tok::Lt || tk == Tok::Le || tk == Tok::Gt || tk == Tok::Ge || tk == Tok::Ne)) {
                op_at = i;
                break;
            }
        }
        if (op_at >= cond.end) return fl;
        TokRange clhs = strip_parens({cond.beg, op_at});
        TokRange crhs = strip_parens({op_at + 1, cond.end});
        auto is_var = [&](TokRange r) { return r.size() == 1 && toks[r.beg].kind == Tok::Ident && toks[r.beg].sym == fl.var_sym; };
        Tok cmp_tk = toks[op_at].kind;
        if (is_var(clhs)) {
            fl.hi = crhs;
            fl.cmp = cmp_tk == Tok::Lt ? "<" : cmp_tk == Tok::Le ? "<=" : cmp_tk == Tok::Gt ? ">" : cmp_tk == Tok::Ge ? ">=" : "!=";
        } else if (is_var(crhs)) {
            fl.hi = clhs;
            fl.cmp = cmp_tk == Tok::Lt ? ">" : cmp_tk == Tok::Le ? ">=" : cmp_tk == Tok::Gt ? "<" : cmp_tk == Tok::Ge ? "<=" : "!=";
        } else {
            return fl;
        }
        if (fl.hi.empty()) return fl;

        // 3. step: ++v, v++, --v, v--, v += e, v -= e, v = v + e, v = e + v, v = v - e
        step = strip_parens(step);
        if (step.size() == 2 && ((toks[step.beg].kind == Tok::PlusPlus && is_var({step.beg + 1, step.end}))
                                 || (is_var({step.beg, step.beg + 1}) && toks[step.beg + 1].kind == Tok::PlusPlus))) {
            fl.step_const = 1;
        } else if (step.size() == 2
                   && ((toks[step.beg].kind == Tok::MinusMinus && is_var({step.beg + 1, step.end}))
                       || (is_var({step.beg, step.beg + 1}) && toks[step.beg + 1].kind == Tok::MinusMinus))) {
            fl.step_const = -1;
        } else if (usize pe = find_top_tok(step, Tok::PlusEq); pe < step.end && is_var(strip_parens({step.beg, pe}))) {
            fl.step_expr = {pe + 1, step.end};
        } else if (usize me = find_top_tok(step, Tok::MinusEq); me < step.end && is_var(strip_parens({step.beg, me}))) {
            fl.step_expr = {me + 1, step.end};
            fl.step_neg = true;
        } else if (usize ae = find_top_tok(step, Tok::Assign); ae < step.end && is_var(strip_parens({step.beg, ae}))) {
            TokRange rhs = strip_parens({ae + 1, step.end});
            if (usize pl = find_top_tok(rhs, Tok::Plus); pl < rhs.end) {
                TokRange a = strip_parens({rhs.beg, pl}), b = strip_parens({pl + 1, rhs.end});
                if (is_var(a)) fl.step_expr = b;
                else if (is_var(b)) fl.step_expr = a;
                else return fl;
            } else if (usize mi = find_top_tok(rhs, Tok::Minus); mi < rhs.end && is_var(strip_parens({rhs.beg, mi}))) {
                fl.step_expr = {mi + 1, rhs.end};
                fl.step_neg = true;
            } else {
                return fl;
            }
        } else {
            return fl;
        }
        if (fl.step_const == 0 && fl.step_expr.empty()) return fl;

        usize body_end = extract_stmt(hdr_end, end);
        fl.body = {hdr_end, body_end};
        fl.end_pos = body_end;
        fl.ok = true;
        return fl;
    }

    void emit_loop_step_expr(const ForLoopTok& fl, SrcLoc loc, Vec<Token>& dst) {
        if (fl.step_const != 0) {
            code(fl.step_const > 0 ? "1L" : "-1L", loc, dst);
        } else if (fl.step_neg) {
            code("-(long)(", loc, dst);
            copy_raw(fl.step_expr, dst);
            code(")", loc, dst);
        } else {
            code("(long)(", loc, dst);
            copy_raw(fl.step_expr, dst);
            code(")", loc, dst);
        }
    }

    void emit_for_construct(const Vec<ForLoopTok>& loops, const Clauses& cl, u32 id, bool own_parallel, SrcLoc loc,
                            Vec<Token>& dst) {
        String s = std::to_string(id);
        usize nd = loops.size();
        String n_tot = "__omp_n_" + s;

        code("{ ", loc, dst);
        for (usize d = 0; d < nd; ++d) {
            const ForLoopTok& fl = loops[d];
            String ds = s + "_" + std::to_string(d);
            String lo_v = "__omp_lo_" + ds, hi_v = "__omp_hi_" + ds, st_v = "__omp_st_" + ds, n_v = "__omp_nd_" + ds;
            code("long " + lo_v + " = (long)(", loc, dst);
            copy_raw(fl.lo, dst);
            code("); long " + hi_v + " = (long)(", loc, dst);
            copy_raw(fl.hi, dst);
            code("); long " + st_v + " = ", loc, dst);
            emit_loop_step_expr(fl, loc, dst);
            code("; long " + n_v + " = 0; ", loc, dst);
            if (fl.cmp == "<") {
                code("if (" + st_v + " > 0 && " + hi_v + " > " + lo_v + ") " + n_v + " = (" + hi_v + " - " + lo_v + " + "
                     + st_v + " - 1) / " + st_v + "; ", loc, dst);
            } else if (fl.cmp == "<=") {
                code("if (" + st_v + " > 0 && " + hi_v + " >= " + lo_v + ") " + n_v + " = (" + hi_v + " - " + lo_v + ") / "
                     + st_v + " + 1; ", loc, dst);
            } else if (fl.cmp == ">") {
                code("if (" + st_v + " < 0 && " + lo_v + " > " + hi_v + ") " + n_v + " = (" + lo_v + " - " + hi_v + " + (-"
                     + st_v + ") - 1) / (-" + st_v + "); ", loc, dst);
            } else if (fl.cmp == ">=") {
                code("if (" + st_v + " < 0 && " + lo_v + " >= " + hi_v + ") " + n_v + " = (" + lo_v + " - " + hi_v
                     + ") / (-" + st_v + ") + 1; ", loc, dst);
            } else {
                code("if (" + st_v + " > 0 && " + hi_v + " > " + lo_v + ") " + n_v + " = (" + hi_v + " - " + lo_v + " + "
                     + st_v + " - 1) / " + st_v + "; else if (" + st_v + " < 0 && " + lo_v + " > " + hi_v + ") " + n_v
                     + " = (" + lo_v + " - " + hi_v + " + (-" + st_v + ") - 1) / (-" + st_v + "); ", loc, dst);
            }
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

        auto emit_iter_body = [&](const String& k_var) {
            if (nd == 1) {
                const ForLoopTok& fl = loops[0];
                String ds = s + "_0";
                if (fl.decl_type.empty()) {
                    code("decltype(" + fl.var_name + ") " + fl.var_name + " = (decltype(" + fl.var_name + "))(__omp_lo_"
                         + ds + " + " + k_var + " * __omp_st_" + ds + "); (void)" + fl.var_name + "; ", loc, dst);
                } else {
                    copy_raw(fl.decl_type, dst);
                    code(" " + fl.var_name + " = (", loc, dst);
                    copy_raw(fl.decl_type, dst);
                    code(")(__omp_lo_" + ds + " + " + k_var + " * __omp_st_" + ds + "); (void)" + fl.var_name + "; ",
                         loc, dst);
                }
            } else {
                String rem_v = "__omp_crem_" + s;
                code("long " + rem_v + " = " + k_var + "; ", loc, dst);
                for (usize d = 0; d < nd; ++d) {
                    const ForLoopTok& fl = loops[d];
                    String ds = s + "_" + std::to_string(d);
                    String kd = "__omp_kd_" + ds;
                    if (d + 1 < nd) {
                        code("long " + kd + " = " + rem_v + " / __omp_str_" + ds + "; " + rem_v + " %= __omp_str_" + ds
                             + "; ", loc, dst);
                    } else {
                        code("long " + kd + " = " + rem_v + "; ", loc, dst);
                    }
                    if (fl.decl_type.empty()) {
                        code("decltype(" + fl.var_name + ") " + fl.var_name + " = (decltype(" + fl.var_name
                             + "))(__omp_lo_" + ds + " + " + kd + " * __omp_st_" + ds + "); (void)" + fl.var_name
                             + "; ", loc, dst);
                    } else {
                        copy_raw(fl.decl_type, dst);
                        code(" " + fl.var_name + " = (", loc, dst);
                        copy_raw(fl.decl_type, dst);
                        code(")(__omp_lo_" + ds + " + " + kd + " * __omp_st_" + ds + "); (void)" + fl.var_name + "; ",
                             loc, dst);
                    }
                }
            }
            dst.insert(dst.end(), body_toks.begin(), body_toks.end());
            if (!cl.lastprivates.empty()) {
                code(" if (" + k_var + " == " + n_tot + " - 1) { " + emit_lastprivate_copyback(cl, id) + " } ", loc, dst);
            }
        };

        auto emit_workshare = [&] {
            code(emit_private_decls(cl, id), loc, dst);
            code(emit_red_prolog(cl, id), loc, dst);
            String k_var = "__omp_k_" + s;
            String chunk_expr = cl.sched_chunk.empty() ? "1L" : ("(long)(" + cl.sched_chunk + ")");

            if (cl.sched_kind == "runtime") {
                code("auto __omp_iter_" + s + " = [&](long " + k_var + ") { ", loc, dst);
                emit_iter_body(k_var);
                code(" }; int __omp_rk_" + s + " = 1; long __omp_rc_" + s
                     + " = 0; ::__warp_omp_get_runtime_sched(&__omp_rk_" + s + ", &__omp_rc_" + s + "); ", loc, dst);
                code("if (__omp_rk_" + s + " == 2 || __omp_rk_" + s + " == 3) { long* __omp_ctr_" + s
                     + " = ::__warp_omp_work_slot(); long __omp_ch_" + s + " = __omp_rc_" + s + " > 0 ? __omp_rc_" + s
                     + " : 1L; int __omp_gd_" + s + " = (__omp_rk_" + s + " == 3); for (;;) { long __omp_k0_" + s
                     + " = ::__warp_omp_sched_next(__omp_ctr_" + s + ", " + n_tot + ", __omp_ch_" + s + ", __omp_gd_"
                     + s + ", __omp_nth); if (__omp_k0_" + s + " >= " + n_tot + ") break; long __omp_k1_" + s
                     + " = __omp_gd_" + s + " ? (__omp_k0_" + s + " + ((" + n_tot + " - __omp_k0_" + s
                     + ") / (2L * __omp_nth))) : (__omp_k0_" + s + " + __omp_ch_" + s + "); if (__omp_k1_" + s
                     + " < __omp_k0_" + s + " + __omp_ch_" + s + ") __omp_k1_" + s + " = __omp_k0_" + s + " + __omp_ch_"
                     + s + "; if (__omp_k1_" + s + " > " + n_tot + ") __omp_k1_" + s + " = " + n_tot + "; for (long "
                     + k_var + " = __omp_k0_" + s + "; " + k_var + " < __omp_k1_" + s + "; ++" + k_var + ") __omp_iter_"
                     + s + "(" + k_var + "); } } ", loc, dst);
                code("else if (__omp_rc_" + s + " > 0) { long __omp_ch_" + s + " = __omp_rc_" + s
                     + "; for (long __omp_b_" + s + " = (long)__omp_tid * __omp_ch_" + s + "; __omp_b_" + s + " < "
                     + n_tot + "; __omp_b_" + s + " += (long)__omp_nth * __omp_ch_" + s + ") { long __omp_k1_" + s
                     + " = __omp_b_" + s + " + __omp_ch_" + s + "; if (__omp_k1_" + s + " > " + n_tot + ") __omp_k1_"
                     + s + " = " + n_tot + "; for (long " + k_var + " = __omp_b_" + s + "; " + k_var + " < __omp_k1_"
                     + s + "; ++" + k_var + ") __omp_iter_" + s + "(" + k_var + "); } } ", loc, dst);
                code("else { long __omp_base_" + s + " = " + n_tot + " / __omp_nth; long __omp_rem_" + s + " = " + n_tot
                     + " % __omp_nth; long __omp_beg_" + s + " = (long)__omp_tid * __omp_base_" + s
                     + " + ((long)__omp_tid < __omp_rem_" + s + " ? (long)__omp_tid : __omp_rem_" + s
                     + "); long __omp_end_" + s + " = __omp_beg_" + s + " + __omp_base_" + s
                     + " + ((long)__omp_tid < __omp_rem_" + s + " ? 1L : 0L); for (long " + k_var + " = __omp_beg_" + s
                     + "; " + k_var + " < __omp_end_" + s + "; ++" + k_var + ") __omp_iter_" + s + "(" + k_var
                     + "); } ", loc, dst);
            } else if (cl.sched_kind == "dynamic" || cl.sched_kind == "guided") {
                bool guided = cl.sched_kind == "guided";
                code("long* __omp_ctr_" + s + " = ::__warp_omp_work_slot(); long __omp_ch_" + s + " = " + chunk_expr
                     + "; if (__omp_ch_" + s + " < 1) __omp_ch_" + s + " = 1; for (;;) { long __omp_k0_" + s
                     + " = ::__warp_omp_sched_next(__omp_ctr_" + s + ", " + n_tot + ", __omp_ch_" + s + ", "
                     + (guided ? "1" : "0") + ", __omp_nth); if (__omp_k0_" + s + " >= " + n_tot + ") break; ",
                     loc, dst);
                if (guided) {
                    code("long __omp_k1_" + s + " = __omp_k0_" + s + " + ((" + n_tot + " - __omp_k0_" + s
                         + ") / (2L * __omp_nth)); if (__omp_k1_" + s + " < __omp_k0_" + s + " + __omp_ch_" + s
                         + ") __omp_k1_" + s + " = __omp_k0_" + s + " + __omp_ch_" + s + "; if (__omp_k1_" + s + " > "
                         + n_tot + ") __omp_k1_" + s + " = " + n_tot + "; ", loc, dst);
                } else {
                    code("long __omp_k1_" + s + " = __omp_k0_" + s + " + __omp_ch_" + s + "; if (__omp_k1_" + s + " > "
                         + n_tot + ") __omp_k1_" + s + " = " + n_tot + "; ", loc, dst);
                }
                code("for (long " + k_var + " = __omp_k0_" + s + "; " + k_var + " < __omp_k1_" + s + "; ++" + k_var
                     + ") { ", loc, dst);
                emit_iter_body(k_var);
                code(" } } ", loc, dst);
            } else if (!cl.sched_chunk.empty()) {
                code("long __omp_ch_" + s + " = " + chunk_expr + "; if (__omp_ch_" + s + " < 1) __omp_ch_" + s
                     + " = 1; for (long __omp_b_" + s + " = (long)__omp_tid * __omp_ch_" + s + "; __omp_b_" + s + " < "
                     + n_tot + "; __omp_b_" + s + " += (long)__omp_nth * __omp_ch_" + s + ") { long __omp_k1_" + s
                     + " = __omp_b_" + s + " + __omp_ch_" + s + "; if (__omp_k1_" + s + " > " + n_tot + ") __omp_k1_"
                     + s + " = " + n_tot + "; for (long " + k_var + " = __omp_b_" + s + "; " + k_var + " < __omp_k1_"
                     + s + "; ++" + k_var + ") { ", loc, dst);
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
        u8 pad_[2] = {};
    };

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
        // x = x op rhs  OR  x = rhs op x
        usize eq = find_top_tok(expr, Tok::Assign);
        if (eq < expr.end) {
            TokRange lhs = strip_parens({expr.beg, eq});
            TokRange rhs = strip_parens({eq + 1, expr.end});
            int d2 = 0;
            for (usize i = rhs.beg; i < rhs.end; ++i) {
                if (opens(toks[i].kind)) ++d2;
                else if (closes(toks[i].kind) && d2 > 0) --d2;
                else if (d2 == 0) {
                    int b = bin_op_code(toks[i].kind);
                    if (b >= 0) {
                        TokRange a = strip_parens({rhs.beg, i});
                        TokRange c = strip_parens({i + 1, rhs.end});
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
                            else continue;
                            u.x = lhs;
                            u.rhs = a;
                            u.ok = true;
                            return u;
                        }
                    }
                }
            }
        }
        return u;
    }

    void emit_atomic_rmw_call(const AtomicUpdate& u, bool ret_new, i32 order, SrcLoc loc, Vec<Token>& dst) {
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
            code(emit_private_decls(cl, id), loc, dst);
            code(emit_red_prolog(cl, id), loc, dst);
            code("long* __omp_sctr_" + s + " = ::__warp_omp_work_slot(); for (;;) { long __omp_si_" + s
                 + " = ::__warp_omp_sched_next(__omp_sctr_" + s + ", " + std::to_string(secs.size())
                 + "L, 1L, 0, __omp_nth); if (__omp_si_" + s + " >= " + std::to_string(secs.size())
                 + "L) break; switch (__omp_si_" + s + ") { ", loc, dst);
            for (usize idx = 0; idx < secs.size(); ++idx) {
                code("case " + std::to_string(idx) + "L: { ", loc, dst);
                rewrite_range(secs[idx].beg, secs[idx].end, dst);
                if (idx + 1 == secs.size() && !cl.lastprivates.empty()) {
                    code(" " + emit_lastprivate_copyback(cl, id), loc, dst);
                }
                code(" } break; ", loc, dst);
            }
            code("default: break; } } ", loc, dst);
            code(emit_red_epilog(cl, id), loc, dst);
        };

        if (own_parallel) {
            String req = cl.num_threads.empty() ? "0" : ("(int)(" + cl.num_threads + ")");
            if (!cl.if_cond.empty()) req = "((" + cl.if_cond + ") ? (" + req + ") : 1)";
            code("::__warp_omp::run_parallel(" + req + ", [&](int __omp_tid, int __omp_nth) { (void)__omp_tid; (void)__omp_nth; ",
                 loc, dst);
            emit_dispatch();
            code(" });", loc, dst);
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
                if (first.ok) {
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
                        if (!inner.ok || inner.end_pos != b.end) break;
                        loops.push_back(inner);
                    }
                    emit_for_construct(loops, cl, id, d1 == "parallel", loc, dst);
                    k = outer_end;
                    continue;
                }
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
                code("::__warp_omp::run_parallel(" + req
                     + ", [&](int __omp_tid, int __omp_nth) { (void)__omp_tid; (void)__omp_nth; "
                     + emit_private_decls(cl, id) + emit_red_prolog(cl, id), loc, dst);
                rewrite_range(k, b1, dst);
                code(" " + emit_red_epilog(cl, id) + " });", loc, dst);
                k = b1;
                continue;
            }
            if (d1 == "critical") {
                usize b1 = extract_stmt(k, to);
                u32 slot = cl.crit_name.empty() ? 0u : (1u + hash_slot(cl.crit_name));
                code("{ ::__warp_omp::critical_guard __omp_cg_" + std::to_string(id) + "(" + std::to_string(slot)
                     + "); ", loc, dst);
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
