/**
 * @file    cache_module.h
 * @brief   数据缓存与补传模块
 *
 * 基于 SQLite 实现历史数据本地持久化存储，
 * 在网络异常时缓存数据，恢复后自动补传。
 */

#ifndef CACHE_MODULE_H
#define CACHE_MODULE_H

#include "common.h"

/* 缓存模块上下文 */
typedef struct cache_ctx cache_ctx_t;

/* ============================================================================
 * 生命周期
 * ============================================================================ */

/**
 * @brief 初始化缓存模块
 * @param db_path SQLite 数据库文件路径 (如 "/data/gateway_cache.db")
 * @return 上下文指针, NULL=失败
 */
cache_ctx_t* cache_init(const char* db_path);

/**
 * @brief 关闭缓存模块
 */
void cache_close(cache_ctx_t* ctx);

/* ============================================================================
 * 数据存取
 * ============================================================================ */

/**
 * @brief 存储一条传感器数据到本地缓存
 * @param ctx  缓存上下文
 * @param data 传感器数据
 * @return 新记录 ID, <0 错误
 */
int64_t cache_store(cache_ctx_t* ctx, const sensor_data_t* data);

/**
 * @brief 批量存储传感器数据
 * @param ctx   缓存上下文
 * @param datas 数据数组
 * @param count 数据条数
 * @return 成功存储条数
 */
int cache_store_batch(cache_ctx_t* ctx, const sensor_data_t* datas, int count);

/**
 * @brief 获取所有未发送的记录
 * @param ctx       缓存上下文
 * @param records   输出缓冲区 (调用者分配)
 * @param max_count 最大获取条数
 * @return 实际获取条数
 */
int cache_get_unsent(cache_ctx_t* ctx, cache_record_t* records, int max_count);

/**
 * @brief 将记录标记为已发送
 * @param ctx 缓存上下文
 * @param id  记录ID
 */
error_code_t cache_mark_sent(cache_ctx_t* ctx, int64_t id);

/**
 * @brief 批量标记已发送
 * @param ctx 缓存上下文
 * @param ids 记录ID数组
 * @param count 数量
 * @return 成功标记条数
 */
int cache_batch_mark_sent(cache_ctx_t* ctx, const int64_t* ids, int count);

/**
 * @brief 将记录标记为发送失败
 */
error_code_t cache_mark_failed(cache_ctx_t* ctx, int64_t id);

/* ============================================================================
 * 维护操作
 * ============================================================================ */

/**
 * @brief 获取未发送记录数
 */
int cache_get_pending_count(cache_ctx_t* ctx);

/**
 * @brief 清理 N 天前的已发送数据
 * @param ctx  缓存上下文
 * @param days 保留天数
 * @return 删除的记录数
 */
int cache_delete_old(cache_ctx_t* ctx, int days);

/**
 * @brief 获取缓存统计信息
 * @param ctx        缓存上下文
 * @param total_rows 总行数(输出)
 * @param db_size_kb 数据库大小KB(输出)
 */
void cache_get_stats(cache_ctx_t* ctx, int* total_rows, int* db_size_kb);

#endif /* CACHE_MODULE_H */
