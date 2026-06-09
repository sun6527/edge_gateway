/**
 * @file    thread_manager.c
 * @brief   多线程业务处理模块实现
 *
 * 三线程架构:
 *   Thread 1 — 数据采集线程: 周期轮询 Modbus 设备，数据入队
 *   Thread 2 — MQTT 通信线程: 消费数据队列发布到云端，监听指令，心跳维护
 *   Thread 3 — 数据存储线程: 消费数据队列写 SQLite，网络恢复时触发补传
 *
 * 数据流:
 *   Modbus ──> [Data Queue] ──┬──> MQTT Thread ──> Cloud
 *                             ├──> Storage Thread ──> SQLite
 *                             └──> GUI Interface ──> Qt
 */

#include "thread_manager.h"

/* ============================================================================
 * 消息类型定义 (用于消息队列中的 msg_type 区分)
 * ============================================================================ */

#define MSG_TYPE_SENSOR_DATA  1   /* 传感器数据 */
#define MSG_TYPE_GUI_COMMAND  2   /* GUI 下发指令 */
#define MSG_TYPE_MQTT_COMMAND 3   /* 云端下发指令 */
#define MSG_TYPE_SYSTEM_EVENT 4   /* 系统事件 */

/* ============================================================================
 * 内部结构定义
 * ============================================================================ */

struct thread_mgr_ctx {
    /* 配置 */
    thread_mgr_config_t config;

    /* 子模块上下文 */
    modbus_ctx_t*  modbus;
    mqtt_ctx_t*    mqtt;
    cache_ctx_t*   cache;
    monitor_ctx_t* monitor;

    /* 消息队列 */
    msg_queue_t*   data_queue;    /* 数据队列 (传感器数据) */
    msg_queue_t*   cmd_queue;     /* 指令队列 (GUI→底层 / 云端→底层) */

    /* 线程句柄 */
    pthread_t       thread_collect;
    pthread_t       thread_mqtt;
    pthread_t       thread_storage;

    /* 线程运行标志 */
    volatile int    running;
    volatile int    thread_collect_running;
    volatile int    thread_mqtt_running;
    volatile int    thread_storage_running;

    /* 线程暂停标志 */
    volatile int    thread_collect_paused;
    volatile int    thread_mqtt_paused;
    volatile int    thread_storage_paused;

    /* 互斥锁 */
    pthread_mutex_t pause_mutex;

    /* 实时数据快照 (供 GUI 拉取) */
    sensor_data_t   latest_data[MODBUS_MAX_DEVICES];
    int             latest_data_count;
    pthread_mutex_t latest_data_mutex;

    /* 统计 */
    system_stats_t  stats;
    pthread_mutex_t stats_mutex;
};

/* ============================================================================
 * 默认配置
 * ============================================================================ */

static const thread_mgr_config_t default_config = {
    .collect_interval_ms   = 2000,     /* 2秒采集一次 */
    .mqtt_loop_interval_ms = 100,      /* MQTT 网络循环 100ms */
    .storage_interval_ms   = 5000,     /* 5秒落盘一次 */
    .heartbeat_interval_ms = 15000,    /* 15秒心跳 */
    .retransmit_interval_ms = 30000,   /* 30秒检查补传 */
    .watchdog_interval_ms  = 5000,     /* 5秒看门狗检查 */
};

/* ============================================================================
 * 内部: 采集线程
 * ============================================================================ */

static void* collect_thread_func(void* arg) {
    thread_mgr_ctx_t* ctx = (thread_mgr_ctx_t*)arg;
    LOG_INFO("THREAD", "collect thread started, interval=%dms",
             ctx->config.collect_interval_ms);

    ctx->thread_collect_running = 1;

    while (ctx->running) {
        /* 检查暂停 */
        if (ctx->thread_collect_paused) {
            sleep_ms(100);
            continue;
        }

        /* 看门狗喂狗 */
        if (ctx->monitor) {
            monitor_heartbeat(ctx->monitor, MONITOR_MODULE_MODBUS);
            monitor_heartbeat(ctx->monitor, MONITOR_MODULE_THREAD);
        }

        /* 执行一轮采集 */
        int collected = modbus_collect_cycle(ctx->modbus);

        /* 更新统计 */
        pthread_mutex_lock(&ctx->stats_mutex);
        ctx->stats.collect_total++;
        if (collected > 0) {
            ctx->stats.collect_success += collected;
        } else {
            ctx->stats.collect_fail++;
        }
        if (ctx->stats.collect_total > 0) {
            ctx->stats.collect_success_rate =
                100.0 * (double)ctx->stats.collect_success /
                (double)ctx->stats.collect_total;
        }
        pthread_mutex_unlock(&ctx->stats_mutex);

        /* 采集完成，等待下一个周期 */
        sleep_ms(ctx->config.collect_interval_ms);
    }

    ctx->thread_collect_running = 0;
    LOG_INFO("THREAD", "collect thread stopped");
    return NULL;
}

/* ============================================================================
 * 内部: MQTT 线程
 * ============================================================================ */

static void* mqtt_thread_func(void* arg) {
    thread_mgr_ctx_t* ctx = (thread_mgr_ctx_t*)arg;
    LOG_INFO("THREAD", "MQTT thread started");

    ctx->thread_mqtt_running = 1;

    time_t last_heartbeat  = 0;
    time_t last_reconnect_check = 0;

    while (ctx->running) {
        if (ctx->thread_mqtt_paused) {
            sleep_ms(100);
            continue;
        }

        time_t now = timestamp_now_sec();

        /* 看门狗喂狗 */
        if (ctx->monitor) {
            monitor_heartbeat(ctx->monitor, MONITOR_MODULE_MQTT);
        }

        /* MQTT网络循环 */
        mqtt_loop_once(ctx->mqtt);

        /* ---------- 消费数据队列 -> 发布到云端 ---------- */
        if (mqtt_is_connected(ctx->mqtt)) {
            size_t data_size;
            int    msg_type;
            sensor_data_t* sdata = (sensor_data_t*)msg_queue_pop_timeout(
                ctx->data_queue, &data_size, &msg_type, 50);  /* 50ms超时,不阻塞 */

            if (sdata && msg_type == MSG_TYPE_SENSOR_DATA) {
                error_code_t err = mqtt_publish_data(ctx->mqtt, sdata);
                free(sdata);

                pthread_mutex_lock(&ctx->stats_mutex);
                ctx->stats.mqtt_publish_total++;
                if (err == ERR_OK) {
                    ctx->stats.mqtt_publish_success++;
                } else {
                    ctx->stats.mqtt_publish_fail++;
                }
                if (ctx->stats.mqtt_publish_total > 0) {
                    ctx->stats.mqtt_success_rate =
                        100.0 * (double)ctx->stats.mqtt_publish_success /
                        (double)ctx->stats.mqtt_publish_total;
                }
                pthread_mutex_unlock(&ctx->stats_mutex);
            }
        }

        /* ---------- 心跳 ---------- */
        if (now - last_heartbeat >= ctx->config.heartbeat_interval_ms / 1000) {
            if (mqtt_is_connected(ctx->mqtt)) {
                mqtt_heartbeat(ctx->mqtt);
            }
            last_heartbeat = now;
        }

        /* ---------- 检查重连 ---------- */
        if (!mqtt_is_connected(ctx->mqtt) &&
            now - last_reconnect_check >= 5) {
            mqtt_auto_reconnect(ctx->mqtt);
            last_reconnect_check = now;
        }

        /* ---------- 更新统计 ---------- */
        pthread_mutex_lock(&ctx->stats_mutex);
        ctx->stats.modbus_connected = modbus_is_connected(ctx->modbus);
        ctx->stats.mqtt_connected   = mqtt_is_connected(ctx->mqtt);
        ctx->stats.thread_collect_running  = ctx->thread_collect_running;
        ctx->stats.thread_mqtt_running     = ctx->thread_mqtt_running;
        ctx->stats.thread_storage_running  = ctx->thread_storage_running;
        ctx->stats.cache_pending_count = cache_get_pending_count(ctx->cache);
        ctx->stats.uptime_sec = monitor_get_uptime_sec(ctx->monitor);
        pthread_mutex_unlock(&ctx->stats_mutex);

        /* 网络事件循环间隙 */
        sleep_ms(10);
    }

    ctx->thread_mqtt_running = 0;
    LOG_INFO("THREAD", "MQTT thread stopped");
    return NULL;
}

/* ============================================================================
 * 内部: 存储线程
 * ============================================================================ */

static void* storage_thread_func(void* arg) {
    thread_mgr_ctx_t* ctx = (thread_mgr_ctx_t*)arg;
    LOG_INFO("THREAD", "storage thread started, interval=%dms",
             ctx->config.storage_interval_ms);

    ctx->thread_storage_running = 1;

    time_t last_store   = 0;
    time_t last_retrans = 0;
    time_t last_cleanup = 0;

    /* 批量存储缓冲区 */
    #define STORAGE_BATCH_SIZE 64
    sensor_data_t batch_buffer[STORAGE_BATCH_SIZE];
    int           batch_count = 0;

    while (ctx->running) {
        if (ctx->thread_storage_paused) {
            sleep_ms(100);
            continue;
        }

        time_t now = timestamp_now_sec();

        /* 看门狗喂狗 */
        if (ctx->monitor) {
            monitor_heartbeat(ctx->monitor, MONITOR_MODULE_CACHE);
        }

        /* ---------- 消费数据队列 -> 写入缓存 ---------- */
        size_t data_size;
        int    msg_type;
        sensor_data_t* sdata = (sensor_data_t*)msg_queue_pop_timeout(
            ctx->data_queue, &data_size, &msg_type, 100);

        if (sdata && msg_type == MSG_TYPE_SENSOR_DATA) {
            /* 加入批量缓冲区 */
            memcpy(&batch_buffer[batch_count], sdata, sizeof(sensor_data_t));
            batch_count++;
            free(sdata);
        }

        /* 定时批量落盘 */
        if (batch_count > 0 &&
            (batch_count >= STORAGE_BATCH_SIZE ||
             now - last_store >= ctx->config.storage_interval_ms / 1000)) {

            cache_store_batch(ctx->cache, batch_buffer, batch_count);

            pthread_mutex_lock(&ctx->stats_mutex);
            ctx->stats.cache_total_stored += batch_count;
            pthread_mutex_unlock(&ctx->stats_mutex);

            LOG_DEBUG("THREAD", "storage flushed %d records to SQLite", batch_count);
            batch_count = 0;
            last_store  = now;
        }

        /* ---------- 补传检查 ---------- */
        if (mqtt_is_connected(ctx->mqtt) &&
            now - last_retrans >= ctx->config.retransmit_interval_ms / 1000) {

            int pending = cache_get_pending_count(ctx->cache);
            LOG_DEBUG("THREAD", "retransmit check: %d pending records", pending);

            if (pending > 0) {
                cache_record_t recs[128];
                int fetched = cache_get_unsent(ctx->cache, recs,
                                                sizeof(recs) / sizeof(recs[0]));

                LOG_INFO("THREAD", "retransmitting %d cached records", fetched);

                int64_t sent_ids[128];
                int sent_count = 0;
                int fail_count = 0;

                for (int i = 0; i < fetched; i++) {
                    /* 构造 payload 并发布 */
                    char payload[GATEWAY_PAYLOAD_MAX];
                    int len = snprintf(payload, sizeof(payload),
                        "{\"device_id\":\"%s\",\"data_type\":\"%s\","
                        "\"value\":%.4f,\"unit\":\"%s\",\"timestamp\":%ld,"
                        "\"cached\":true}",
                        recs[i].device_id, recs[i].data_type,
                        recs[i].data_value, recs[i].unit,
                        (long)recs[i].timestamp);

                    error_code_t err = mqtt_publish(ctx->mqtt,
                        NULL, payload, len, -1);  /* NULL topic = use default */

                    if (err == ERR_OK) {
                        sent_ids[sent_count++] = recs[i].id;
                    } else {
                        cache_mark_failed(ctx->cache, recs[i].id);
                        fail_count++;
                    }

                    /* 补传不要太快, 避免冲击网络 */
                    sleep_ms(50);
                }

                /* 批量标记已发送 */
                if (sent_count > 0) {
                    cache_batch_mark_sent(ctx->cache, sent_ids, sent_count);
                    pthread_mutex_lock(&ctx->stats_mutex);
                    ctx->stats.cache_total_sent += sent_count;
                    pthread_mutex_unlock(&ctx->stats_mutex);
                }

                LOG_INFO("THREAD", "retransmit done: %d sent, %d failed",
                         sent_count, fail_count);
            }

            last_retrans = now;
        }

        /* ---------- 定期清理过期数据 ---------- */
        if (now - last_cleanup >= 3600) {  /* 每小时清理一次 */
            cache_delete_old(ctx->cache, 30);  /* 保留30天 */
            last_cleanup = now;
        }

        sleep_ms(50);
    }

    /* 退出前落盘剩余数据 */
    if (batch_count > 0) {
        cache_store_batch(ctx->cache, batch_buffer, batch_count);
        LOG_INFO("THREAD", "exit flush: %d records", batch_count);
    }

    ctx->thread_storage_running = 0;
    LOG_INFO("THREAD", "storage thread stopped");
    return NULL;
}

/* ============================================================================
 * 生命周期
 * ============================================================================ */

thread_mgr_ctx_t* thread_mgr_init(const thread_mgr_config_t* config,
                                   modbus_ctx_t*  modbus,
                                   mqtt_ctx_t*    mqtt,
                                   cache_ctx_t*   cache,
                                   monitor_ctx_t* monitor) {
    if (!modbus || !mqtt || !cache || !monitor) {
        LOG_ERROR("THREAD", "null module context");
        return NULL;
    }

    thread_mgr_ctx_t* ctx = (thread_mgr_ctx_t*)calloc(1, sizeof(thread_mgr_ctx_t));
    if (!ctx) return NULL;

    /* 配置 */
    if (config) {
        memcpy(&ctx->config, config, sizeof(thread_mgr_config_t));
    } else {
        memcpy(&ctx->config, &default_config, sizeof(thread_mgr_config_t));
    }

    ctx->modbus  = modbus;
    ctx->mqtt    = mqtt;
    ctx->cache   = cache;
    ctx->monitor = monitor;

    /* 创建消息队列 */
    ctx->data_queue = msg_queue_create(MSG_QUEUE_CAPACITY);
    ctx->cmd_queue  = msg_queue_create(256);

    /* 初始化互斥锁 */
    pthread_mutex_init(&ctx->pause_mutex, NULL);
    pthread_mutex_init(&ctx->latest_data_mutex, NULL);
    pthread_mutex_init(&ctx->stats_mutex, NULL);

    ctx->running = 0;

    /* 初始化统计 */
    ctx->stats.start_time = timestamp_now_sec();

    LOG_INFO("THREAD", "initialized");
    return ctx;
}

error_code_t thread_mgr_start(thread_mgr_ctx_t* ctx) {
    if (!ctx) return ERR_NULL_POINTER;

    ctx->running = 1;
    int rc;

    /* 启动采集线程 */
    rc = pthread_create(&ctx->thread_collect, NULL,
                         collect_thread_func, ctx);
    if (rc != 0) {
        LOG_ERROR("THREAD", "create collect thread failed: %s", strerror(rc));
        ctx->running = 0;
        return ERR_THREAD_CREATE;
    }

    /* 启动 MQTT 线程 */
    rc = pthread_create(&ctx->thread_mqtt, NULL,
                         mqtt_thread_func, ctx);
    if (rc != 0) {
        LOG_ERROR("THREAD", "create MQTT thread failed: %s", strerror(rc));
        ctx->running = 0;
        pthread_join(ctx->thread_collect, NULL);
        return ERR_THREAD_CREATE;
    }

    /* 启动存储线程 */
    rc = pthread_create(&ctx->thread_storage, NULL,
                         storage_thread_func, ctx);
    if (rc != 0) {
        LOG_ERROR("THREAD", "create storage thread failed: %s", strerror(rc));
        ctx->running = 0;
        pthread_join(ctx->thread_collect, NULL);
        pthread_join(ctx->thread_mqtt, NULL);
        return ERR_THREAD_CREATE;
    }

    LOG_INFO("THREAD", "all 3 threads started");
    return ERR_OK;
}

void thread_mgr_stop(thread_mgr_ctx_t* ctx) {
    if (!ctx) return;

    LOG_INFO("THREAD", "stopping all threads...");

    /* 通知线程退出 */
    ctx->running = 0;

    /* 唤醒可能阻塞在队列上的线程 */
    msg_queue_block(ctx->data_queue);
    msg_queue_block(ctx->cmd_queue);

    /* 等待线程退出 */
    if (ctx->thread_collect_running) {
        pthread_join(ctx->thread_collect, NULL);
    }
    if (ctx->thread_mqtt_running) {
        pthread_join(ctx->thread_mqtt, NULL);
    }
    if (ctx->thread_storage_running) {
        pthread_join(ctx->thread_storage, NULL);
    }

    LOG_INFO("THREAD", "all threads stopped");
}

/* ============================================================================
 * 消息队列
 * ============================================================================ */

msg_queue_t* thread_mgr_get_data_queue(thread_mgr_ctx_t* ctx) {
    return ctx ? ctx->data_queue : NULL;
}

msg_queue_t* thread_mgr_get_cmd_queue(thread_mgr_ctx_t* ctx) {
    return ctx ? ctx->cmd_queue : NULL;
}

/* ============================================================================
 * 运行状态
 * ============================================================================ */

const system_stats_t* thread_mgr_get_stats(thread_mgr_ctx_t* ctx) {
    if (!ctx) return NULL;

    pthread_mutex_lock(&ctx->stats_mutex);
    ctx->stats.uptime_sec = (uint64_t)(timestamp_now_sec() - ctx->stats.start_time);
    pthread_mutex_unlock(&ctx->stats_mutex);

    return &ctx->stats;
}

error_code_t thread_mgr_pause_thread(thread_mgr_ctx_t* ctx,
                                      int thread_id, int pause) {
    if (!ctx) return ERR_NULL_POINTER;

    pthread_mutex_lock(&ctx->pause_mutex);

    switch (thread_id) {
    case 0:
        ctx->thread_collect_paused = pause;
        LOG_INFO("THREAD", "collect thread %s", pause ? "paused" : "resumed");
        break;
    case 1:
        ctx->thread_mqtt_paused = pause;
        LOG_INFO("THREAD", "MQTT thread %s", pause ? "paused" : "resumed");
        break;
    case 2:
        ctx->thread_storage_paused = pause;
        LOG_INFO("THREAD", "storage thread %s", pause ? "paused" : "resumed");
        break;
    default:
        pthread_mutex_unlock(&ctx->pause_mutex);
        return ERR_INVALID_PARAM;
    }

    pthread_mutex_unlock(&ctx->pause_mutex);
    return ERR_OK;
}
