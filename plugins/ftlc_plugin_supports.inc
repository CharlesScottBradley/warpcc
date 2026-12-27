// Pre-lexed plugin support headers baked into libimage.bin by mkimage.
FTLC_PLUGIN_SUPPORT(warpdb_schema, R"(namespace warpdb {
template <std::size_t ParamCount>
struct CompiledSqlLiteral {
    const char* sql;
    std::size_t length;
    static constexpr std::size_t param_count = ParamCount;
    constexpr std::string_view view() const noexcept { return {sql, length}; }
    constexpr const char* c_str() const noexcept { return sql; }
};
}
)")
