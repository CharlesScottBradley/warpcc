// MIT License, see LICENSE
// Copyright (c) 2026 Charles Scott Bradley
//
// WarpDB compile-time schema provider (__import(".../table.meta.json"))
// and compile-time validated SQL literal plugin (wsql`SELECT ... WHERE x > $1`).

#include "plugin/plugin.h"

namespace Ftl::Plugins::WarpdbSchema {

using Ftl::Plugin::FileIn;
using Ftl::Plugin::LiteralIn;
using Ftl::Plugin::Out;

#define FTLC_PLUGIN_SUPPORT(name, text) inline constexpr const char* support_##name = text;
#include "ftlc_plugin_supports.inc"
#undef FTLC_PLUGIN_SUPPORT
inline constexpr const char* support = support_warpdb_schema;

namespace {

bool is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
bool is_ident_char(char c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}
bool is_ws(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}
char lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? char(c | 0x20) : c;
}
bool ieq(StringView a, StringView b) {
    if (a.size() != b.size()) return false;
    for (usize i = 0; i < a.size(); ++i)
        if (lower_ascii(a[i]) != lower_ascii(b[i])) return false;
    return true;
}

String validate_ident(StringView n) {
    if (n.empty() || !is_ident_start(n[0])) return "is not a valid C++ identifier";
    for (char c : n)
        if (!is_ident_char(c)) return "is not a valid C++ identifier";
    if (Ftl::is_c_cxx_keyword(n)) return "is a C++ keyword";
    if (n == "table_name" || n == "num_rows" || n == "format_version"
        || n == "column_count" || n == "column_names")
        return "conflicts with generated metadata member";
    return "";
}

StringView warp_type_to_cxx(StringView t) {
    if (ieq(t, "int32") || ieq(t, "date32")) return "std::int32_t";
    if (ieq(t, "int64") || ieq(t, "timestamp") || ieq(t, "timestamptz")
        || ieq(t, "time") || ieq(t, "decimal64"))
        return "std::int64_t";
    if (ieq(t, "decimal128")) return "__int128";
    if (ieq(t, "float32")) return "float";
    if (ieq(t, "float64")) return "double";
    if (ieq(t, "bool")) return "bool";
    if (ieq(t, "string") || ieq(t, "german_string") || ieq(t, "dict_string")
        || ieq(t, "varchar") || ieq(t, "text"))
        return "std::string";
    return "";
}

bool is_hex_digit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
String cxx_i64_lit(i64 v) {
    if (v == (-9223372036854775807LL - 1LL)) return "(-9223372036854775807LL - 1LL)";
    return std::to_string(v) + "LL";
}
String cxx_i32_lit(i64 v) {
    if (v == -2147483648LL) return "(-2147483647 - 1)";
    return std::to_string(i32(v));
}

// Minimal zero-dependency JSON parser for WarpDB table.meta.json files.
struct JsonParser {
    const FileIn& in;
    StringView s;
    u32 pos = 0;
    bool failed = false;

    void skip_ws() {
        while (pos < s.size() && is_ws(s[pos])) ++pos;
    }
    bool fail(u32 at, StringView msg) {
        if (!failed) in.error(at, msg, 1);
        failed = true;
        return false;
    }
    bool expect(char c) {
        skip_ws();
        if (pos >= s.size() || s[pos] != c)
            return fail(pos < s.size() ? pos : u32(s.size()), String("expected '") + c + "' in WarpDB metadata JSON");
        ++pos;
        return true;
    }
    bool parse_string(String& out, u32& at_out) {
        skip_ws();
        if (pos >= s.size() || s[pos] != '"')
            return fail(pos, "expected JSON string");
        at_out = pos;
        ++pos;
        out.clear();
        while (pos < s.size() && s[pos] != '"') {
            char c = s[pos++];
            if (u8(c) < 0x20u) return fail(pos - 1, "unescaped control character in JSON string");
            if (c == '\\') {
                if (pos >= s.size()) return fail(at_out, "unterminated escape in JSON string");
                char e = s[pos++];
                if (e == '"' || e == '\\' || e == '/') out += e;
                else if (e == 'n') out += '\n';
                else if (e == 't') out += '\t';
                else if (e == 'r') out += '\r';
                else if (e == 'b') out += '\b';
                else if (e == 'f') out += '\f';
                else if (e == 'u') {
                    if (pos + 4 > s.size()) return fail(pos - 1, "truncated \\uXXXX escape in JSON string");
                    for (u32 k = 0; k < 4; ++k) {
                        if (!is_hex_digit(s[pos + k]))
                            return fail(pos + k, "invalid hex digit in \\uXXXX JSON escape");
                    }
                    pos += 4;
                    out += '?';
                } else return fail(pos - 1, "invalid JSON escape sequence");
            } else {
                out += c;
            }
        }
        if (pos >= s.size() || s[pos] != '"') return fail(at_out, "unterminated JSON string");
        ++pos;
        return true;
    }
    bool parse_int(i64& out) {
        skip_ws();
        u32 start = pos;
        bool neg = false;
        if (pos < s.size() && s[pos] == '-') neg = true, ++pos;
        if (pos >= s.size() || s[pos] < '0' || s[pos] > '9') return fail(start, "expected JSON integer");
        constexpr u64 kInt64Max = (u64(1) << 63) - 1u;
        constexpr u64 kInt64MinMag = u64(1) << 63;
        u64 limit = neg ? kInt64MinMag : kInt64Max;
        u64 acc = 0;
        while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') {
            u64 d = u64(s[pos++] - '0');
            if (acc > (limit - d) / 10u) return fail(start, "JSON integer out of 64-bit signed range");
            acc = acc * 10u + d;
        }
        if (pos < s.size() && (s[pos] == '.' || s[pos] == 'e' || s[pos] == 'E'))
            return fail(start, "expected JSON integer, got floating-point number");
        if (neg) {
            if (acc == kInt64MinMag) out = i64(-9223372036854775807LL - 1LL);
            else out = -i64(acc);
        } else {
            out = i64(acc);
        }
        return true;
    }
    bool parse_bool(bool& out) {
        skip_ws();
        if (s.substr(pos).starts_with("true")) return pos += 4, out = true, true;
        if (s.substr(pos).starts_with("false")) return pos += 5, out = false, true;
        return fail(pos, "expected JSON boolean");
    }
    bool skip_value(int depth = 0) {
        if (depth > 64) return fail(pos, "JSON nesting depth exceeded");
        skip_ws();
        if (pos >= s.size()) return fail(pos, "unexpected end of JSON");
        char c = s[pos];
        if (c == '"') {
            String tmp;
            u32 at = 0;
            return parse_string(tmp, at);
        }
        if (c == '{') {
            ++pos;
            skip_ws();
            if (pos < s.size() && s[pos] == '}') return ++pos, true;
            for (;;) {
                String k;
                u32 kat = 0;
                if (!parse_string(k, kat) || !expect(':') || !skip_value(depth + 1)) return false;
                skip_ws();
                if (pos < s.size() && s[pos] == ',') { ++pos; continue; }
                return expect('}');
            }
        }
        if (c == '[') {
            ++pos;
            skip_ws();
            if (pos < s.size() && s[pos] == ']') return ++pos, true;
            for (;;) {
                if (!skip_value(depth + 1)) return false;
                skip_ws();
                if (pos < s.size() && s[pos] == ',') { ++pos; continue; }
                return expect(']');
            }
        }
        if (s.substr(pos).starts_with("true")) return pos += 4, true;
        if (s.substr(pos).starts_with("false")) return pos += 5, true;
        if (s.substr(pos).starts_with("null")) return pos += 4, true;
        if (c == '-' || (c >= '0' && c <= '9')) {
            if (s[pos] == '-') ++pos;
            while (pos < s.size() && ((s[pos] >= '0' && s[pos] <= '9') || s[pos] == '.'
                                      || s[pos] == 'e' || s[pos] == 'E' || s[pos] == '+' || s[pos] == '-'))
                ++pos;
            return true;
        }
        return fail(pos, "unexpected token in WarpDB metadata JSON");
    }
};

struct ColSpec {
    String name;
    u32 name_at = 0;
    String dtype;
    u32 dtype_at = 0;
    bool has_nulls = false;
};

void provide_schema(const FileIn& in, Out& out) {
    JsonParser jp{in, in.bytes};
    if (!jp.expect('{')) return;
    String table_name;
    u32 table_name_at = 0;
    i64 num_rows = 0;
    i64 format_version = 2;
    u32 format_version_at = 0;
    Vec<ColSpec> cols;
    bool saw_columns = false;

    jp.skip_ws();
    if (jp.pos < jp.s.size() && jp.s[jp.pos] != '}') {
        for (;;) {
            String key;
            u32 kat = 0;
            if (!jp.parse_string(key, kat) || !jp.expect(':')) return;
            if (key == "name") {
                if (!jp.parse_string(table_name, table_name_at)) return;
            } else if (key == "num_rows") {
                if (!jp.parse_int(num_rows)) return;
            } else if (key == "format_version" || key == "version") {
                format_version_at = jp.pos;
                if (!jp.parse_int(format_version)) return;
            } else if (key == "columns") {
                saw_columns = true;
                if (!jp.expect('[')) return;
                jp.skip_ws();
                if (jp.pos < jp.s.size() && jp.s[jp.pos] != ']') {
                    for (;;) {
                        if (!jp.expect('{')) return;
                        ColSpec cs;
                        jp.skip_ws();
                        if (jp.pos < jp.s.size() && jp.s[jp.pos] != '}') {
                            for (;;) {
                                String ck;
                                u32 ckat = 0;
                                if (!jp.parse_string(ck, ckat) || !jp.expect(':')) return;
                                if (ck == "name") {
                                    if (!jp.parse_string(cs.name, cs.name_at)) return;
                                } else if (ck == "type" || ck == "dtype") {
                                    if (!jp.parse_string(cs.dtype, cs.dtype_at)) return;
                                } else if (ck == "has_nulls") {
                                    if (!jp.parse_bool(cs.has_nulls)) return;
                                } else {
                                    if (!jp.skip_value()) return;
                                }
                                jp.skip_ws();
                                if (jp.pos < jp.s.size() && jp.s[jp.pos] == ',') { ++jp.pos; continue; }
                                if (!jp.expect('}')) return;
                                break;
                            }
                        } else {
                            if (!jp.expect('}')) return;
                        }
                        cols.push_back(std::move(cs));
                        jp.skip_ws();
                        if (jp.pos < jp.s.size() && jp.s[jp.pos] == ',') { ++jp.pos; continue; }
                        if (!jp.expect(']')) return;
                        break;
                    }
                } else {
                    if (!jp.expect(']')) return;
                }
            } else {
                if (!jp.skip_value()) return;
            }
            jp.skip_ws();
            if (jp.pos < jp.s.size() && jp.s[jp.pos] == ',') { ++jp.pos; continue; }
            if (!jp.expect('}')) return;
            break;
        }
    } else {
        if (!jp.expect('}')) return;
    }

    jp.skip_ws();
    if (jp.pos != jp.s.size()) {
        jp.fail(jp.pos, "unexpected trailing content after WarpDB metadata JSON object");
        return;
    }

    if (format_version < -2147483648LL || format_version > 2147483647LL) {
        in.error(format_version_at, "WarpDB format_version out of 32-bit int range");
        return;
    }

    if (table_name.empty()) {
        in.error(0, "WarpDB table metadata missing required \"name\" field");
        return;
    }
    if (!saw_columns) {
        in.error(0, "WarpDB table metadata missing required \"columns\" array");
        return;
    }
    if (String why = validate_ident(table_name); !why.empty()) {
        in.error(table_name_at, "WarpDB table name '" + table_name + "' " + why);
        return;
    }
    for (usize i = 0; i < cols.size(); ++i) {
        const ColSpec& c = cols[i];
        if (c.name.empty()) {
            in.error(c.name_at, "WarpDB column entry missing \"name\"");
            return;
        }
        if (String why = validate_ident(c.name); !why.empty()) {
            in.error(c.name_at, "WarpDB column name '" + c.name + "' " + why);
            return;
        }
        for (usize j = 0; j < i; ++j) {
            if (cols[j].name == c.name) {
                in.error(c.name_at, "duplicate WarpDB column '" + c.name + "'");
                return;
            }
        }
        if (warp_type_to_cxx(c.dtype).empty()) {
            in.error(c.dtype_at, "unsupported WarpDB column type '" + c.dtype + "'");
            return;
        }
    }

    String sname = table_name + "_row";
    out.code("struct " + sname + " {", table_name_at);
    for (const ColSpec& c : cols) {
        String cty(warp_type_to_cxx(c.dtype));
        out.code(c.has_nulls ? "std::optional<" + cty + ">" : cty, c.dtype_at);
        out.code(c.name + ";", c.name_at);
    }
    out.code("static constexpr const char* table_name =", table_name_at);
    out.string(table_name, table_name_at);
    out.code("; static constexpr long long num_rows = " + cxx_i64_lit(num_rows)
                 + "; static constexpr int format_version = " + cxx_i32_lit(format_version)
                 + "; static constexpr std::size_t column_count = " + std::to_string(cols.size())
                 + "UL; static constexpr std::array<const char*, " + std::to_string(cols.size())
                 + "UL> column_names = {",
             table_name_at);
    for (usize i = 0; i < cols.size(); ++i) {
        if (i) out.code(",", cols[i].name_at);
        out.string(cols[i].name, cols[i].name_at);
    }
    out.code("}; };", table_name_at);
}

void wsql_literal(const LiteralIn& in, Out& out) {
    for (const LiteralIn::Part& p : in.parts) {
        if (p.hole) {
            out.error(p.begin,
                      "wsql literals forbid ${...} interpolation; use positional parameters ($1, $2, ...)");
            return;
        }
    }
    StringView sql = in.text;
    u32 n = u32(sql.size());
    u32 i = 0;
    auto skip_ws_comments = [&]() -> bool {
        for (;;) {
            while (i < n && is_ws(sql[i])) ++i;
            if (i + 1 < n && sql[i] == '-' && sql[i + 1] == '-') {
                while (i < n && sql[i] != '\n') ++i;
                continue;
            }
            if (i + 1 < n && sql[i] == '/' && sql[i + 1] == '*') {
                u32 start = i;
                i += 2;
                int cdepth = 1;
                while (i < n && cdepth > 0) {
                    if (i + 1 < n && sql[i] == '/' && sql[i + 1] == '*') {
                        ++cdepth;
                        i += 2;
                    } else if (i + 1 < n && sql[i] == '*' && sql[i + 1] == '/') {
                        --cdepth;
                        i += 2;
                    } else {
                        ++i;
                    }
                }
                if (cdepth != 0) {
                    out.error(start, "unterminated block comment in wsql literal", 2);
                    return false;
                }
                continue;
            }
            return true;
        }
    };

    if (!skip_ws_comments()) return;
    if (i >= n) {
        out.error(0, "empty wsql literal");
        return;
    }

    // Allow parenthesized set-op queries like `(SELECT 1) UNION (SELECT 2)`.
    while (i < n && sql[i] == '(') {
        ++i;
        if (!skip_ws_comments()) return;
    }

    // Validate leading SQL keyword.
    u32 kw_start = i;
    while (i < n && (is_ident_start(sql[i]) || (sql[i] >= '0' && sql[i] <= '9'))) ++i;
    StringView first_kw = sql.substr(kw_start, i - kw_start);
    bool valid_head = ieq(first_kw, "SELECT") || ieq(first_kw, "WITH") || ieq(first_kw, "EXPLAIN")
        || ieq(first_kw, "VALUES") || ieq(first_kw, "TABLE")
        || ieq(first_kw, "CREATE") || ieq(first_kw, "INSERT") || ieq(first_kw, "UPDATE")
        || ieq(first_kw, "DELETE") || ieq(first_kw, "DROP") || ieq(first_kw, "ALTER")
        || ieq(first_kw, "TRUNCATE") || ieq(first_kw, "VACUUM") || ieq(first_kw, "CHECKPOINT")
        || ieq(first_kw, "PRAGMA") || ieq(first_kw, "SET") || ieq(first_kw, "BEGIN")
        || ieq(first_kw, "COMMIT") || ieq(first_kw, "ROLLBACK") || ieq(first_kw, "COPY")
        || ieq(first_kw, "SHOW") || ieq(first_kw, "DESCRIBE");
    if (!valid_head) {
        out.error(kw_start, "unsupported or invalid leading SQL keyword '" + String(first_kw) + "'",
                  u32(first_kw.size()));
        return;
    }

    // Full lexical pass: check balanced parentheses, terminated strings/identifiers, dollar-quotes, and $1..$N params.
    i = 0;
    int paren_depth = 0;
    u32 max_param = 0;
    Vec<u8> seen_param;
    while (i < n) {
        if (!skip_ws_comments()) return;
        if (i >= n) break;
        char c = sql[i];
        if (c == '\'' || c == '"') {
            u32 start = i;
            char q = c;
            ++i;
            bool closed = false;
            while (i < n) {
                if (sql[i] == q) {
                    if (i + 1 < n && sql[i + 1] == q) { i += 2; continue; }
                    ++i;
                    closed = true;
                    break;
                }
                ++i;
            }
            if (!closed) {
                out.error(start, q == '\'' ? "unterminated SQL string literal" : "unterminated quoted identifier", 1);
                return;
            }
            continue;
        }
        if (is_ident_start(c)) {
            // Scan full SQL identifier (may contain '$' such as foo$1) so embedded '$1' is not a bind param.
            ++i;
            while (i < n && (is_ident_char(sql[i]) || sql[i] == '$')) ++i;
            continue;
        }
        if (c == '(') { ++paren_depth, ++i; continue; }
        if (c == ')') {
            if (paren_depth == 0) {
                out.error(i, "unmatched ')' in wsql literal", 1);
                return;
            }
            --paren_depth, ++i;
            continue;
        }
        if (c == '$') {
            u32 pstart = i;
            // Support both $$ ... $$ and PostgreSQL tagged dollar-quoted strings $tag$ ... $tag$.
            if (i + 1 < n && (sql[i + 1] == '$' || is_ident_start(sql[i + 1]))) {
                u32 j = i + 1;
                while (j < n && is_ident_char(sql[j])) ++j;
                if (j < n && sql[j] == '$') {
                    StringView delim = sql.substr(pstart, j - pstart + 1);
                    usize end = sql.find(delim, j + 1);
                    if (end == StringView::npos) {
                        out.error(pstart, "unterminated dollar-quoted string " + String(delim) + " in wsql literal",
                                  u32(delim.size()));
                        return;
                    }
                    i = u32(end + delim.size());
                    continue;
                }
            }
            ++i;
            if (i >= n || sql[i] < '0' || sql[i] > '9') {
                out.error(pstart, "invalid SQL parameter placeholder (expected $1, $2, ...)", 1);
                return;
            }
            u32 idx = 0;
            while (i < n && sql[i] >= '0' && sql[i] <= '9') {
                idx = idx * 10 + u32(sql[i++] - '0');
                if (idx > 1024) {
                    out.error(pstart, "SQL parameter index exceeds limit (1024)", i - pstart);
                    return;
                }
            }
            if (i < n && is_ident_start(sql[i])) {
                out.error(pstart, "invalid SQL parameter placeholder", i - pstart + 1);
                return;
            }
            if (idx == 0) {
                out.error(pstart, "SQL parameter indices are 1-based ($0 is invalid)", i - pstart);
                return;
            }
            if (idx > max_param) max_param = idx;
            if (seen_param.size() <= idx) seen_param.resize(idx + 1, 0);
            seen_param[idx] = 1;
            continue;
        }
        ++i;
    }
    if (paren_depth != 0) {
        out.error(n ? n - 1 : 0, "unclosed '(' in wsql literal", 1);
        return;
    }
    for (u32 k = 1; k <= max_param; ++k) {
        if (k >= seen_param.size() || !seen_param[k]) {
            out.error(0, "non-contiguous SQL parameter placeholders (missing $" + std::to_string(k) + ")");
            return;
        }
    }

    out.code("warpdb::CompiledSqlLiteral<" + std::to_string(max_param) + "UL>{", 0);
    out.string(sql, 0);
    out.code(", " + std::to_string(sql.size()) + "UL}", 0);
}

}  // namespace

}  // namespace Ftl::Plugins::WarpdbSchema

FTLC_PLUGIN({
    .name = "warpdb_schema",
    .support = Ftl::Plugins::WarpdbSchema::support,
    .literals = {"wsql"},
    .grammar = "source.sql",
    .language = "sql",
    .literal = Ftl::Plugins::WarpdbSchema::wsql_literal,
    .providers = {".warpdb.json", ".meta.json", "table.meta.json"},
    .provide = Ftl::Plugins::WarpdbSchema::provide_schema,
    .support_headers = {"array", "cstdint", "optional", "string", "string_view"},
});
