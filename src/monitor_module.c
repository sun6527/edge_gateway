/**
 * @file    monitor_module.c
 * @brief   系统稳定性监控模块实现
 *
 * 提供:
 *   - 多模块心跳健康检查
 *   - 分级自动恢复策略 (重试→重连→重启模块→重启系统)
 *   - 日志文件管理
 *   - 运行统计
 */

#include "monitor_module.h"
#include <sys/stat.h>

/* ============================================================================
 * 内部常量
 * ============================================================================ */

#define MONITOR_MAX_MODULES     6
#define MONITOR_DEFAULT_TIMEOUT_MS 30000   /* 默认心跳超时 30 秒 */
#define MONITOR_MAX_LOG_LINE    1024

/* ============================================================================
 * 模块心跳记录
 * ============================================================================ */

typedef struct {
    monitor_target_t module;
    const char*      name;
    int64_t          last_heartbeat_ms;  /* 最后一次心跳时间 */
    int              consecutive_fails;  /* 连续失败次数 */
    int              healthy;            /* 当前是否健康 */
} module_health_t;

/* ============================================================================
 * 内部结构定义
 * ============================================================================ */

struct monitor_ctx {
    /* 心跳 */
    module_health_t  health[MONITOR_MAX_MODULES];
    int              health_count;
    pthread_mutex_t  health_mutex;

    /* 看门狗 */
    volatile int     watchdog_running;
    int              watchdog_timeout_ms;
    pthread_t        watchdog_thread;

    /* 回调 */
    monitor_alert_callback_t    alert_cb;
    void*                       alert_user_data;
    monitor_recovery_callback_t recovery_cb;
    void*                       recovery_user_data;

    /* 日志 */
    FILE*            log_file;
    char             log_path[GATEWAY_PATH_MAX];
    pthread_mutex_t  log_mutex;

    /* 统计 */
    system_stats_t   stats;
    pthread_mutex_t  stats_mutex;

    /* 恢复记录 */
    int              recovery_in_progress[MONITOR_MAX_MODULES];
};

/* ============================================================================
 * 内部辅助
 * ============================================================================ */

static const char* module_name(monitor_target_t module) {
    switch (module) {
    case MONITOR_MODULE_MODBUS: return "MODBUS";
    case MONITOR_MODULE_MQTT:   return "MQTT";
    case MONITOR_MODULE_CACHE:  return "CACHE";
    case MONITOR_MODULE_THREAD: return "THREAD";
    case MONITOR_MODULE_SYSTEM: return "SYSTEM";
    case MONITOR_MODULE_GUI:    return "GUI";
    default:                    return "UNKNOWN";
    }
}

static const char* alert_level_str(alert_level_t level) {
    switch (level) {
    case ALERT_INFO:     return "INFO";
    case ALERT_WARNING:  return "WARNING";
    case ALERT_CRITICAL: return "CRITICAL";
    case ALERT_FATAL:    return "FATAL";
    default:             return "DEBUG";
    }
}

/**
 * @brief 根据连续失败次数确定恢复动作
 */
static recovery_action_t determine_recovery_action(int consecutive_fails) {
    if (consecutive_fails <= 2) return RECOVERY_RETRY;
    if (consecutive_fails <= 4) return RECOVERY_RECONNECT;
    if (consecutive_fails <= 8) return RECOVERY_RESTART_MODULE;
    return RECOVERY_RESTART_SYSTEM;
}

/* ============================================================================
 * 看门狗线程
 * ============================================================================ */

static void* watchdog_thread_func(void* arg) {
    monitor_ctx_t* ctx = (monitor_ctx_t*)arg;

    LOG_INFO("MONITOR", "watchdog thread started, interval=%dms",
             ctx->watchdog_timeout_ms);

    while (ctx->watchdog_running) {
        sleep_ms(ctx->watchdog_timeout_ms / 2);

        pthread_mutex_lock(&ctx->health_mutex);
        int64_t now = timestamp_now_ms();

        for (int i = 0; i < ctx->health_count; i++) {
            int64_t elapsed = now - ctx->health[i].last_heartbeat_ms;

            if (elapsed > ctx->watchdog_timeout_ms) {
                ctx->health[i].healthy = 0;
                ctx->health[i].consecutive_fails++;

                LOG_WARN("MONITOR", "module %s heartbeat timeout (%lldms)",
                         ctx->health[i].name, (long long)elapsed);

                /* 触发恢复 */
                recovery_action_t action = determine_recovery_action(
                    ctx->health[i].consecutive_fails);

                if (ctx->recovery_cb && !ctx->recovery_in_progress[i]) {
                    ctx->recovery_in_progress[i] = 1;
                    pthread_mutex_unlock(&ctx->health_mutex);

                    error_code_t err = ctx->recovery_cb(
                        ctx->health[i].module, action,
                        ctx->recovery_user_data);

                    pthread_mutex_lock(&ctx->health_mutex);
                    ctx->recovery_in_progress[i] = 0;

                    if (err == ERR_OK) {
                        ctx->health[i].healthy = 1;
                        ctx->health[i].consecutive_fails = 0;
                    }
                }
            }
        }
        pthread_mutex_unlock(&ctx->health_mutex);
    }

    LOG_INFO("MONITOR", "watchdog thread stopped");
    return NULL;
}

/* ============================================================================
 * 生命周期
 * ============================================================================ */

monitor_ctx_t* monitor_init(const char* log_path) {
    monitor_ctx_t* ctx = (monitor_ctx_t*)calloc(1, sizeof(monitor_ctx_t));
    if (!ctx) return NULL;

    pthread_mutex_init(&ctx->health_mutex, NULL);
    pthread_mutex_init(&ctx->log_mutex,    NULL);
    pthread_mutex_init(&ctx->stats_mutex,  NULL);

    /* 初始化模块健康记录 */
    const monitor_target_t modules[] = {
        MONITOR_MODULE_MODBUS,
        MONITOR_MODULE_MQTT,
        MONITOR_MODULE_CACHE,
        MONITOR_MODULE_THREAD,
        MONITOR_MODULE_SYSTEM,
        MONITOR_MODULE_GUI,
    };

    ctx->health_count = MONITOR_MAX_MODULES;
    int64_t now = timestamp_now_ms();

    for (int i = 0; i < ctx->health_count; i++) {
        ctx->health[i].module           = modules[i];
        ctx->health[i].name             = module_name(modules[i]);
        ctx->health[i].last_heartbeat_ms = now;
        ctx->health[i].consecutive_fails = 0;
        ctx->health[i].healthy           = 1;
        ctx->recovery_in_progress[i]     = 0;
    }

    /* 日志文件 */
    if (log_path) {
        safe_strcpy(ctx->log_path, log_path, sizeof(ctx->log_path));
        ctx->log_file = fopen(log_path, "a");
        if (ctx->log_file) {
            setbuf(ctx->log_file, NULL);  /* 行缓冲 */
        }
    }

    ctx->watchdog_timeout_ms = MONITOR_DEFAULT_TIMEOUT_MS;
    ctx->stats.start_time    = timestamp_now_sec();

    LOG_INFO("MONITOR", "initialized log=%s", log_path ? log_path : "console");
    return ctx;
}

void monitor_close(monitor_ctx_t* ctx) {
    if (!ctx) return;

    /* 停止看门狗 */
    if (ctx->watchdog_running) {
        ctx->watchdog_running = 0;
        pthread_join(ctx->watchdog_thread, NULL);
    }

    if (ctx->log_file) {
        fclose(ctx->log_file);
    }

    pthread_mutex_destroy(&ctx->health_mutex);
    pthread_mutex_destroy(&ctx->log_mutex);
    pthread_mutex_destroy(&ctx->stats_mutex);

    LOG_INFO("MONITOR", "closed");
    free(ctx);
}

/* ============================================================================
 * 回调注册
 * ============================================================================ */

void monitor_set_alert_callback(monitor_ctx_t* ctx,
                                 monitor_alert_callback_t cb, void* user_data) {
    if (!ctx) return;
    ctx->alert_cb       = cb;
    ctx->alert_user_data = user_data;
}

void monitor_set_recovery_callback(monitor_ctx_t* ctx,
                                    monitor_recovery_callback_t cb,
                                    void* user_data) {
    if (!ctx) return;
    ctx->recovery_cb       = cb;
    ctx->recovery_user_data = user_data;
}

/* ============================================================================
 * 看门狗
 * ============================================================================ */

error_code_t monitor_start_watchdog(monitor_ctx_t* ctx, int timeout_ms) {
    if (!ctx) return ERR_NULL_POINTER;

    ctx->watchdog_timeout_ms = timeout_ms > 0 ? timeout_ms
                                                : MONITOR_DEFAULT_TIMEOUT_MS;
    ctx->watchdog_running = 1;

    int rc = pthread_create(&ctx->watchdog_thread, NULL,
                             watchdog_thread_func, ctx);
    if (rc != 0) {
        ctx->watchdog_running = 0;
        LOG_ERROR("MONITOR", "create watchdog thread failed: %s", strerror(rc));
        return ERR_THREAD_CREATE;
    }

    LOG_INFO("MONITOR", "watchdog started, timeout=%dms", ctx->watchdog_timeout_ms);
    return ERR_OK;
}

void monitor_feed_watchdog(monitor_ctx_t* ctx) {
    /* 更新所有模块心跳 — 各模块应在正常工作时主动调用 monitor_heartbeat */
    (void)ctx;
}

/* ============================================================================
 * 健康检查
 * ============================================================================ */

void monitor_heartbeat(monitor_ctx_t* ctx, monitor_target_t module) {
    if (!ctx) return;

    pthread_mutex_lock(&ctx->health_mutex);
    for (int i = 0; i < ctx->health_count; i++) {
        if (ctx->health[i].module == module) {
            ctx->health[i].last_heartbeat_ms = timestamp_now_ms();
            if (!ctx->health[i].healthy) {
                ctx->health[i].healthy = 1;
                ctx->health[i].consecutive_fails = 0;

                LOG_INFO("MONITOR", "module %s recovered", ctx->health[i].name);
            }
            break;
        }
    }
    pthread_mutex_unlock(&ctx->health_mutex);
}

int monitor_check_health(monitor_ctx_t* ctx, monitor_target_t module,
                          int timeout_ms) {
    if (!ctx) return 1;  /* 无监控上下文时默认健康 */

    if (timeout_ms <= 0) timeout_ms = MONITOR_DEFAULT_TIMEOUT_MS;

    pthread_mutex_lock(&ctx->health_mutex);
    int64_t now = timestamp_now_ms();
    int healthy = 1;

    for (int i = 0; i < ctx->health_count; i++) {
        if (ctx->health[i].module == module) {
            int64_t elapsed = now - ctx->health[i].last_heartbeat_ms;
            healthy = (elapsed <= timeout_ms);
            break;
        }
    }
    pthread_mutex_unlock(&ctx->health_mutex);

    return healthy;
}

int monitor_check_all(monitor_ctx_t* ctx) {
    if (!ctx) return 0;

    int unhealthy = 0;
    pthread_mutex_lock(&ctx->health_mutex);

    for (int i = 0; i < ctx->health_count; i++) {
        if (!monitor_check_health(ctx, ctx->health[i].module,
                                   ctx->watchdog_timeout_ms)) {
            unhealthy++;
        }
    }

    pthread_mutex_unlock(&ctx->health_mutex);
    return unhealthy;
}

/* ============================================================================
 * 恢复策略
 * ============================================================================ */

recovery_action_t monitor_trigger_recovery(monitor_ctx_t* ctx,
                                            monitor_target_t module,
                                            error_code_t error) {
    if (!ctx) return RECOVERY_NONE;

    pthread_mutex_lock(&ctx->health_mutex);

    /* 更新失败计数 */
    int fail_count = 0;
    for (int i = 0; i < ctx->health_count; i++) {
        if (ctx->health[i].module == module) {
            ctx->health[i].consecutive_fails++;
            ctx->health[i].healthy = 0;
            fail_count = ctx->health[i].consecutive_fails;
            break;
        }
    }

    recovery_action_t action = determine_recovery_action(fail_count);
    int recovery_idx = -1;

    for (int i = 0; i < ctx->health_count; i++) {
        if (ctx->health[i].module == module) {
            recovery_idx = i;
            break;
        }
    }

    pthread_mutex_unlock(&ctx->health_mutex);

    LOG_WARN("MONITOR", "module %s fail_count=%d error=%s action=%d",
             module_name(module), fail_count, error_str(error), action);

    /* 执行恢复 */
    if (ctx->recovery_cb && recovery_idx >= 0) {
        ctx->recovery_in_progress[recovery_idx] = 1;

        error_code_t rc = ctx->recovery_cb(module, action,
                                            ctx->recovery_user_data);

        ctx->recovery_in_progress[recovery_idx] = 0;

        if (rc == ERR_OK) {
            monitor_reset_fail_count(ctx, module);

            /* 通知 GUI: 模块已恢复 */
            if (ctx->alert_cb) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Module %s recovered after action %d",
                         module_name(module), action);
                ctx->alert_cb(ALERT_INFO, module, msg, ctx->alert_user_data);
            }
        }
    }

    return action;
}

int monitor_get_fail_count(monitor_ctx_t* ctx, monitor_target_t module) {
    if (!ctx) return 0;

    pthread_mutex_lock(&ctx->health_mutex);
    int count = 0;
    for (int i = 0; i < ctx->health_count; i++) {
        if (ctx->health[i].module == module) {
            count = ctx->health[i].consecutive_fails;
            break;
        }
    }
    pthread_mutex_unlock(&ctx->health_mutex);
    return count;
}

void monitor_reset_fail_count(monitor_ctx_t* ctx, monitor_target_t module) {
    if (!ctx) return;

    pthread_mutex_lock(&ctx->health_mutex);
    for (int i = 0; i < ctx->health_count; i++) {
        if (ctx->health[i].module == module) {
            ctx->health[i].consecutive_fails = 0;
            ctx->health[i].healthy = 1;
            break;
        }
    }
    pthread_mutex_unlock(&ctx->health_mutex);
}

/* ============================================================================
 * 日志 & 统计
 * ============================================================================ */

void monitor_log_event(monitor_ctx_t* ctx, alert_level_t level,
                        monitor_target_t module, const char* fmt, ...) {
    if (!ctx) return;

    /* 格式化消息 */
    char msg[MONITOR_MAX_LOG_LINE];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    /* 写日志文件 */
    pthread_mutex_lock(&ctx->log_mutex);

    time_t now = timestamp_now_sec();
    struct tm tm_info;
    localtime_r(&now, &tm_info);

    char time_buf[32];
    strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", &tm_info);

    if (ctx->log_file) {
        fprintf(ctx->log_file, "[%s] [%s] [%s] %s\n",
                time_buf, alert_level_str(level),
                module_name(module), msg);
    }

    /* 同时输出到标准日志 */
    LOG_PRINT((level == ALERT_INFO)    ? LOG_LEVEL_INFO :
              (level == ALERT_WARNING) ? LOG_LEVEL_WARN :
              (level == ALERT_CRITICAL) ? LOG_LEVEL_ERROR :
                                          LOG_LEVEL_FATAL,
              "MONITOR", "[%s] %s", module_name(module), msg);

    pthread_mutex_unlock(&ctx->log_mutex);

    /* 通知告警回调 */
    if (ctx->alert_cb) {
        ctx->alert_cb(level, module, msg, ctx->alert_user_data);
    }
}

const system_stats_t* monitor_get_stats(monitor_ctx_t* ctx) {
    if (!ctx) return NULL;

    pthread_mutex_lock(&ctx->stats_mutex);
    ctx->stats.uptime_sec = (uint64_t)(timestamp_now_sec() - ctx->stats.start_time);
    pthread_mutex_unlock(&ctx->stats_mutex);

    return &ctx->stats;
}

uint64_t monitor_get_uptime_sec(monitor_ctx_t* ctx) {
    if (!ctx) return 0;
    return (uint64_t)(timestamp_now_sec() - ctx->stats.start_time);
}
