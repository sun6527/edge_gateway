/**
 * @file    cache_module.c
 * @brief   数据缓存与补传模块实现
 *
 * 基于 SQLite3 嵌入式数据库实现。
 * 编译依赖: sqlite3-dev / sqlite-devel
 * 链接选项: -lsqlite3
 */

#include "cache_module.h"
#include <sqlite3.h>

/* ============================================================================
 * 内部结构定义
 * ============================================================================ */

struct cache_ctx {
    sqlite3*    db;
    char        db_path[GATEWAY_PATH_MAX];

    /* 预编译语句 (提高性能) */
    sqlite3_stmt* stmt_insert;
    sqlite3_stmt* stmt_select_unsent;
    sqlite3_stmt* stmt_mark_sent;
    sqlite3_stmt* stmt_mark_failed;
    sqlite3_stmt* stmt_count_pending;
    sqlite3_stmt* stmt_delete_old;
};

/* ============================================================================
 * 内部辅助函数
 * ============================================================================ */

static error_code_t cache_create_tables(cache_ctx_t* ctx) {
    const char* sql =
        "CREATE TABLE IF NOT EXISTS data_cache ("
        "  id          INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  device_id   TEXT    NOT NULL,"
        "  data_type   TEXT    NOT NULL,"
        "  data_value  REAL    NOT NULL,"
        "  unit        TEXT,"
        "  timestamp   INTEGER NOT NULL,"
        "  status      INTEGER DEFAULT 0,"  /* 0=未发送, 1=已发送, 2=发送失败 */
        "  retry_count INTEGER DEFAULT 0,"
        "  created_at  INTEGER,"
        "  updated_at  INTEGER"
        ");"

        "CREATE INDEX IF NOT EXISTS idx_cache_status "
        "  ON data_cache(status);"

        "CREATE INDEX IF NOT EXISTS idx_cache_timestamp "
        "  ON data_cache(timestamp);"

        "CREATE INDEX IF NOT EXISTS idx_cache_device "
        "  ON data_cache(device_id);";

    char* err_msg = NULL;
    int rc = sqlite3_exec(ctx->db, sql, NULL, NULL, &err_msg);
    if (rc != SQLITE_OK) {
        LOG_ERROR("CACHE", "create tables failed: %s", err_msg);
        sqlite3_free(err_msg);
        return ERR_CACHE_WRITE;
    }

    return ERR_OK;
}

static error_code_t cache_prepare_statements(cache_ctx_t* ctx) {
    int rc;

    rc = sqlite3_prepare_v2(ctx->db,
        "INSERT INTO data_cache (device_id, data_type, data_value, unit, "
        "  timestamp, status, retry_count, created_at, updated_at) "
        "VALUES (?, ?, ?, ?, ?, 0, 0, ?, ?);",
        -1, &ctx->stmt_insert, NULL);

    rc |= sqlite3_prepare_v2(ctx->db,
        "SELECT id, device_id, data_type, data_value, unit, timestamp, "
        "  status, retry_count, created_at, updated_at "
        "FROM data_cache WHERE status != 1 "
        "ORDER BY timestamp ASC LIMIT ?;",
        -1, &ctx->stmt_select_unsent, NULL);

    rc |= sqlite3_prepare_v2(ctx->db,
        "UPDATE data_cache SET status=1, updated_at=? WHERE id=?;",
        -1, &ctx->stmt_mark_sent, NULL);

    rc |= sqlite3_prepare_v2(ctx->db,
        "UPDATE data_cache SET status=2, retry_count=retry_count+1, "
        "updated_at=? WHERE id=?;",
        -1, &ctx->stmt_mark_failed, NULL);

    rc |= sqlite3_prepare_v2(ctx->db,
        "SELECT COUNT(*) FROM data_cache WHERE status != 1;",
        -1, &ctx->stmt_count_pending, NULL);

    rc |= sqlite3_prepare_v2(ctx->db,
        "DELETE FROM data_cache WHERE status=1 AND timestamp < ?;",
        -1, &ctx->stmt_delete_old, NULL);

    if (rc != SQLITE_OK) {
        LOG_ERROR("CACHE", "prepare statements failed: %s",
                  sqlite3_errmsg(ctx->db));
        return ERR_CACHE_READ;
    }

    return ERR_OK;
}

/* ============================================================================
 * 生命周期
 * ============================================================================ */

cache_ctx_t* cache_init(const char* db_path) {
    if (!db_path) return NULL;

    cache_ctx_t* ctx = (cache_ctx_t*)calloc(1, sizeof(cache_ctx_t));
    if (!ctx) return NULL;

    safe_strcpy(ctx->db_path, db_path, sizeof(ctx->db_path));

    /* 打开数据库 */
    int rc = sqlite3_open_v2(db_path, &ctx->db,
                              SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                              SQLITE_OPEN_FULLMUTEX, NULL);
    if (rc != SQLITE_OK) {
        LOG_ERROR("CACHE", "open %s failed: %s", db_path,
                  sqlite3_errmsg(ctx->db));
        free(ctx);
        return NULL;
    }

    /* 启用 WAL 模式提高并发性能 */
    char* err_msg = NULL;
    sqlite3_exec(ctx->db, "PRAGMA journal_mode=WAL;", NULL, NULL, &err_msg);
    sqlite3_exec(ctx->db, "PRAGMA synchronous=NORMAL;", NULL, NULL, NULL);
    sqlite3_exec(ctx->db, "PRAGMA cache_size=4000;", NULL, NULL, NULL);

    /* 建表 */
    if (cache_create_tables(ctx) != ERR_OK) {
        sqlite3_close(ctx->db);
        free(ctx);
        return NULL;
    }

    /* 预编译语句 */
    if (cache_prepare_statements(ctx) != ERR_OK) {
        sqlite3_close(ctx->db);
        free(ctx);
        return NULL;
    }

    LOG_INFO("CACHE", "initialized db=%s", db_path);
    return ctx;
}

void cache_close(cache_ctx_t* ctx) {
    if (!ctx) return;

    if (ctx->stmt_insert)        sqlite3_finalize(ctx->stmt_insert);
    if (ctx->stmt_select_unsent) sqlite3_finalize(ctx->stmt_select_unsent);
    if (ctx->stmt_mark_sent)     sqlite3_finalize(ctx->stmt_mark_sent);
    if (ctx->stmt_mark_failed)   sqlite3_finalize(ctx->stmt_mark_failed);
    if (ctx->stmt_count_pending) sqlite3_finalize(ctx->stmt_count_pending);
    if (ctx->stmt_delete_old)    sqlite3_finalize(ctx->stmt_delete_old);

    if (ctx->db) {
        sqlite3_close(ctx->db);
        ctx->db = NULL;
    }

    LOG_INFO("CACHE", "closed");
    free(ctx);
}

/* ============================================================================
 * 数据存取
 * ============================================================================ */

int64_t cache_store(cache_ctx_t* ctx, const sensor_data_t* data) {
    if (!ctx || !data) return ERR_NULL_POINTER;

    sqlite3_stmt* stmt = ctx->stmt_insert;
    time_t now = timestamp_now_sec();

    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);

    sqlite3_bind_text(stmt, 1, data->device_id,  -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, data->data_type,  -1, SQLITE_STATIC);
    sqlite3_bind_double(stmt, 3, data->data_value);
    sqlite3_bind_text(stmt, 4, data->unit,       -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 5, (sqlite3_int64)data->timestamp);
    sqlite3_bind_int64(stmt, 6, (sqlite3_int64)now);
    sqlite3_bind_int64(stmt, 7, (sqlite3_int64)now);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        LOG_ERROR("CACHE", "insert failed: %s", sqlite3_errmsg(ctx->db));
        return ERR_CACHE_WRITE;
    }

    return (int64_t)sqlite3_last_insert_rowid(ctx->db);
}

int cache_store_batch(cache_ctx_t* ctx, const sensor_data_t* datas, int count) {
    if (!ctx || !datas || count <= 0) return 0;

    int stored = 0;

    /* 使用事务批量插入 */
    sqlite3_exec(ctx->db, "BEGIN TRANSACTION;", NULL, NULL, NULL);

    for (int i = 0; i < count; i++) {
        if (cache_store(ctx, &datas[i]) > 0) {
            stored++;
        }
    }

    sqlite3_exec(ctx->db, "COMMIT;", NULL, NULL, NULL);

    LOG_DEBUG("CACHE", "batch stored %d/%d records", stored, count);
    return stored;
}

int cache_get_unsent(cache_ctx_t* ctx, cache_record_t* records, int max_count) {
    if (!ctx || !records || max_count <= 0) return 0;

    sqlite3_stmt* stmt = ctx->stmt_select_unsent;
    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
    sqlite3_bind_int(stmt, 1, max_count);

    int count = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW && count < max_count) {
        cache_record_t* rec = &records[count];
        rec->id          = sqlite3_column_int64(stmt, 0);
        safe_strcpy(rec->device_id,
                    (const char*)sqlite3_column_text(stmt, 1),
                    sizeof(rec->device_id));
        safe_strcpy(rec->data_type,
                    (const char*)sqlite3_column_text(stmt, 2),
                    sizeof(rec->data_type));
        rec->data_value  = sqlite3_column_double(stmt, 3);
        safe_strcpy(rec->unit,
                    (const char*)sqlite3_column_text(stmt, 4),
                    sizeof(rec->unit));
        rec->timestamp   = (time_t)sqlite3_column_int64(stmt, 5);
        rec->status      = sqlite3_column_int(stmt, 6);
        rec->retry_count = sqlite3_column_int(stmt, 7);
        rec->created_at  = (time_t)sqlite3_column_int64(stmt, 8);
        rec->updated_at  = (time_t)sqlite3_column_int64(stmt, 9);
        count++;
    }

    return count;
}

error_code_t cache_mark_sent(cache_ctx_t* ctx, int64_t id) {
    if (!ctx) return ERR_NULL_POINTER;

    sqlite3_stmt* stmt = ctx->stmt_mark_sent;
    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)timestamp_now_sec());
    sqlite3_bind_int64(stmt, 2, id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        LOG_ERROR("CACHE", "mark_sent(%lld) failed: %s",
                  (long long)id, sqlite3_errmsg(ctx->db));
        return ERR_CACHE_WRITE;
    }

    return ERR_OK;
}

int cache_batch_mark_sent(cache_ctx_t* ctx, const int64_t* ids, int count) {
    if (!ctx || !ids || count <= 0) return 0;

    int marked = 0;
    sqlite3_exec(ctx->db, "BEGIN TRANSACTION;", NULL, NULL, NULL);

    for (int i = 0; i < count; i++) {
        if (cache_mark_sent(ctx, ids[i]) == ERR_OK) {
            marked++;
        }
    }

    sqlite3_exec(ctx->db, "COMMIT;", NULL, NULL, NULL);
    return marked;
}

error_code_t cache_mark_failed(cache_ctx_t* ctx, int64_t id) {
    if (!ctx) return ERR_NULL_POINTER;

    sqlite3_stmt* stmt = ctx->stmt_mark_failed;
    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)timestamp_now_sec());
    sqlite3_bind_int64(stmt, 2, id);

    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
        return ERR_CACHE_WRITE;
    }

    return ERR_OK;
}

/* ============================================================================
 * 维护操作
 * ============================================================================ */

int cache_get_pending_count(cache_ctx_t* ctx) {
    if (!ctx) return 0;

    sqlite3_stmt* stmt = ctx->stmt_count_pending;
    sqlite3_reset(stmt);

    int count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = sqlite3_column_int(stmt, 0);
    }

    return count;
}

int cache_delete_old(cache_ctx_t* ctx, int days) {
    if (!ctx || days <= 0) return 0;

    sqlite3_stmt* stmt = ctx->stmt_delete_old;
    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);

    time_t threshold = timestamp_now_sec() - (days * 86400);
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)threshold);

    int deleted = 0;
    /* 逐行删除并计数 */
    while (sqlite3_step(stmt) == SQLITE_DONE) {
        deleted += sqlite3_changes(ctx->db);
    }

    LOG_INFO("CACHE", "deleted %d old records (older than %d days)",
             deleted, days);
    return deleted;
}

void cache_get_stats(cache_ctx_t* ctx, int* total_rows, int* db_size_kb) {
    if (!ctx) return;

    if (total_rows) {
        sqlite3_stmt* stmt;
        if (sqlite3_prepare_v2(ctx->db, "SELECT COUNT(*) FROM data_cache;",
                               -1, &stmt, NULL) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                *total_rows = sqlite3_column_int(stmt, 0);
            }
            sqlite3_finalize(stmt);
        }
    }

    if (db_size_kb) {
        /* 简单估算: 使用 page_count * page_size / 1024 */
        sqlite3_stmt* stmt;
        if (sqlite3_prepare_v2(ctx->db, "PRAGMA page_count;",
                               -1, &stmt, NULL) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                int pages = sqlite3_column_int(stmt, 0);
                *db_size_kb = pages * 4;  /* 默认 page_size=4096 → KB */
            }
            sqlite3_finalize(stmt);
        }
    }
}
