/* A strictly read-only view of SQLite. Every function returns a SQLite result code, or one of
 * the BW_ codes below, and hands results back through out-parameters. Handles are opaque. */
#include <limits.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    BW_NOT_READ_ONLY = 10001, /* the connection or statement could write */
    BW_BAD_PATH = 10002,      /* not absolute, or holds a NUL */
    BW_TOO_SMALL = 10003,     /* the caller's buffer cannot hold the column */
};

/* What a statement may do: select, read, call functions, and ask for data_version or table_info.
 * Transactions, savepoints, attached databases, other pragmas and every write are refused when
 * the statement is compiled, and again if SQLite has to compile it anew. */
static int authorize(void *ctx, int action, const char *a, const char *b, const char *schema, const char *trigger) {
    (void)ctx;
    (void)schema;
    (void)trigger;
    switch (action) {
    case SQLITE_SELECT:
    case SQLITE_READ:
    case SQLITE_FUNCTION:
        return SQLITE_OK;
    case SQLITE_PRAGMA:
        if (a && !b && sqlite3_stricmp(a, "data_version") == 0) return SQLITE_OK;
        if (a && b && sqlite3_stricmp(a, "table_info") == 0) return SQLITE_OK;
        return SQLITE_DENY;
    default:
        return SQLITE_DENY;
    }
}

/* Whether `pragma` answers `want`. SQLite ignores a pragma it does not know without a word. */
static int pragma_is(sqlite3 *db, const char *pragma, int want) {
    sqlite3_stmt *st = NULL;
    int ok = sqlite3_prepare_v2(db, pragma, -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW &&
             sqlite3_column_int(st, 0) == want;
    sqlite3_finalize(st);
    return ok;
}

/* On failure nothing stays open and *out is 0. */
int32_t bw_sq_open(const uint8_t *path, size_t len, uint64_t *out) {
    *out = 0;
    if (len == 0 || path[0] != '/' || memchr(path, 0, len)) return BW_BAD_PATH;
    char *file = malloc(len + 1);
    if (!file) return SQLITE_NOMEM;
    memcpy(file, path, len);
    file[len] = 0;
    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(file, &db, SQLITE_OPEN_READONLY, NULL);
    free(file);
    if (rc == SQLITE_OK) rc = sqlite3_extended_result_codes(db, 1);
    if (rc == SQLITE_OK && sqlite3_db_readonly(db, "main") != 1) rc = BW_NOT_READ_ONLY;
    if (rc == SQLITE_OK) rc = sqlite3_enable_load_extension(db, 0);
    if (rc == SQLITE_OK)
        rc = sqlite3_exec(db, "PRAGMA query_only = ON; PRAGMA trusted_schema = OFF; PRAGMA busy_timeout = 20;",
                          NULL, NULL, NULL);
    if (rc == SQLITE_OK && !(pragma_is(db, "PRAGMA query_only", 1) && pragma_is(db, "PRAGMA trusted_schema", 0) &&
                             pragma_is(db, "PRAGMA busy_timeout", 20)))
        rc = BW_NOT_READ_ONLY;
    /* Last, because it refuses the pragmas above. */
    if (rc == SQLITE_OK) rc = sqlite3_set_authorizer(db, authorize, NULL);
    if (rc != SQLITE_OK) {
        sqlite3_close(db); /* a failed open still hands back a connection to close; NULL is fine */
        return rc;
    }
    *out = (uint64_t)(uintptr_t)db;
    return SQLITE_OK;
}

/* SQLITE_BUSY, with the connection still open, when a statement was not finalized. */
int32_t bw_sq_close(uint64_t db) { return sqlite3_close((sqlite3 *)(uintptr_t)db); }

/* 1 when no transaction is open, neither one of BEGIN nor one a statement left behind. */
int32_t bw_sq_is_idle(uint64_t handle) {
    sqlite3 *db = (sqlite3 *)(uintptr_t)handle;
    return sqlite3_get_autocommit(db) != 0 && sqlite3_txn_state(db, NULL) == SQLITE_TXN_NONE;
}

/* Compiles one statement, refusing any that could write. */
int32_t bw_sq_prepare(uint64_t db, const uint8_t *sql, size_t len, uint64_t *out) {
    *out = 0;
    if (len > INT_MAX) return SQLITE_TOOBIG;
    sqlite3_stmt *st = NULL;
    int rc = sqlite3_prepare_v2((sqlite3 *)(uintptr_t)db, (const char *)sql, (int)len, &st, NULL);
    if (rc != SQLITE_OK) return rc;
    if (!st) return SQLITE_MISUSE;
    if (!sqlite3_stmt_readonly(st)) {
        sqlite3_finalize(st);
        return BW_NOT_READ_ONLY;
    }
    *out = (uint64_t)(uintptr_t)st;
    return SQLITE_OK;
}

int32_t bw_sq_step(uint64_t st) { return sqlite3_step((sqlite3_stmt *)(uintptr_t)st); }

/* Columns in the current row. Ask after a step returned SQLITE_ROW: the first step may compile the
 * statement again, against a schema with other columns. */
int32_t bw_sq_column_count(uint64_t st) { return sqlite3_column_count((sqlite3_stmt *)(uintptr_t)st); }

/* Whether the current row has column `col`. There is none without a row. */
static int has_column(sqlite3_stmt *st, int32_t col) { return col >= 0 && col < sqlite3_data_count(st); }

/* The byte length of a column as text, or -1 for NULL. SQLITE_RANGE when there is no such column. */
int32_t bw_sq_text_len(uint64_t stmt, int32_t col, int64_t *out) {
    sqlite3_stmt *st = (sqlite3_stmt *)(uintptr_t)stmt;
    *out = -1;
    if (!has_column(st, col)) return SQLITE_RANGE;
    if (sqlite3_column_type(st, col) == SQLITE_NULL) return SQLITE_OK;
    /* column_text first: it may convert, and column_bytes then counts the converted text. */
    if (!sqlite3_column_text(st, col)) return SQLITE_NOMEM;
    *out = sqlite3_column_bytes(st, col);
    return SQLITE_OK;
}

/* Copies a column's text into the caller's buffer, which must hold all of it. */
int32_t bw_sq_text_copy(uint64_t stmt, int32_t col, uint8_t *buf, size_t cap) {
    sqlite3_stmt *st = (sqlite3_stmt *)(uintptr_t)stmt;
    if (!has_column(st, col)) return SQLITE_RANGE;
    const unsigned char *text = sqlite3_column_text(st, col);
    size_t n = (size_t)sqlite3_column_bytes(st, col);
    if (n > cap) return BW_TOO_SMALL;
    if (n && !text) return SQLITE_NOMEM;
    if (n) memcpy(buf, text, n);
    return SQLITE_OK;
}

/* Ends the statement and with it the read transaction it held, and drops cached B-tree pages so
 * idle connections do not hold a multi-megabyte SQLite page cache in RSS. */
void bw_sq_finalize(uint64_t st) {
    sqlite3_stmt *stmt = (sqlite3_stmt *)(uintptr_t)st;
    sqlite3 *db = stmt ? sqlite3_db_handle(stmt) : NULL;
    sqlite3_reset(stmt);
    sqlite3_finalize(stmt);
    if (db) (void)sqlite3_db_release_memory(db);
}
