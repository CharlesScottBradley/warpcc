#include <cstdio>
struct sqlite3;
struct sqlite3_stmt;
extern "C" {
    const char* sqlite3_libversion();
    int sqlite3_open(const char* filename, sqlite3** ppDb);
    int sqlite3_exec(sqlite3* db, const char* sql, void* cb, void* arg, char** errmsg);
    int sqlite3_prepare_v2(sqlite3* db, const char* zSql, int nByte, sqlite3_stmt** ppStmt, const char** pzTail);
    int sqlite3_step(sqlite3_stmt* pStmt);
    int sqlite3_column_int(sqlite3_stmt* pStmt, int iCol);
    int sqlite3_finalize(sqlite3_stmt* pStmt);
    int sqlite3_close(sqlite3* db);
}
int main() {
    sqlite3* db = nullptr;
    if (sqlite3_open(":memory:", &db) != 0) return 1;
    if (sqlite3_exec(db, "CREATE TABLE t(x INT); INSERT INTO t VALUES (10),(20),(12);", nullptr, nullptr, nullptr) != 0) return 2;
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT SUM(x) FROM t;", -1, &st, nullptr) != 0) return 3;
    int sum = 0;
    if (sqlite3_step(st) == 100) sum = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(db);
    if (sum != 42) return 4;
    std::printf("PASS_SQLITE3 version=%s sum=%d\n", sqlite3_libversion(), sum);
    return 0;
}
