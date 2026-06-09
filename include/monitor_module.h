/**
 * @file    monitor_module.h
 * @brief   系统稳定性监控模块
 *
 * 提供通信异常检测、自动恢复、分级告警、看门狗、
 * 日志文件管理及系统运行统计功能。
 */

#ifndef MONITOR_MODULE_H
#define MONITOR_MODULE_H

#include "common.h"

/* 监控上下文 */
typedef struct monitor_ctx monitor_ctx_t;

/* 告警级别 */
typedef enum {
    ALERT_INFO     = 0,
    ALERT_WARNING  = 1,
    ALERT_CRITICAL = 2,
    ALERT_FATAL    = 3,
} alert_level_t;

/* 模块标识 */
typedef enum {
    MONITOR_MODULE_MODBUS  = 0,
    MONITOR_MODULE_MQTT    = 1,
    MONITOR_MODULE_CACHE   = 2,
    MONITOR_MODULE_THREAD  = 3,
    MONITOR_MODULE_SYSTEM  = 4,
    MONITOR_MODULE_GUI     = 5,
} monitor_target_t;

/* 恢复动作 */
typedef enum {
    RECOVERY_NONE     = 0,
    RECOVERY_RETRY    = 1,   /* 重试当前操作 */
    RECOVERY_RECONNECT = 2,  /* 重新连接 */
    RECOVERY_RESTART_MODULE = 3, /* 重启模块 */
    RECOVERY_RESTART_SYSTEM = 4, /* 重启系统 */
} recovery_action_t;

/* 告警回调 */
typedef void (*monitor_alert_callback_t)(alert_level_t level,
                                          monitor_target_t module,
                                          const char* message,
                                          void* user_data);

/* 恢复触发回调 */
typedef error_code_t (*monitor_recovery_callback_t)(monitor_target_t module,
                                                     recovery_action_t action,
                                                     void* user_data);

/* ============================================================================
 * 生命周期
 * ============================================================================ */

/**
 * @brief 初始化监控模块
 * @param log_path 日志文件路径 (NULL=仅控制台输出)
 */
monitor_ctx_t* monitor_init(const char* log_path);

void monitor_close(monitor_ctx_t* ctx);

/* ============================================================================
 * 回调注册
 * ============================================================================ */

void monitor_set_alert_callback(monitor_ctx_t* ctx,
                                 monitor_alert_callback_t cb, void* user_data);
void monitor_set_recovery_callback(monitor_ctx_t* ctx,
                                    monitor_recovery_callback_t cb, void* user_data);

/* ============================================================================
 * 健康检查
 * ============================================================================ */

/**
 * @brief 更新模块心跳时间 (各模块在正常工作时周期性调用)
 */
void monitor_heartbeat(monitor_ctx_t* ctx, monitor_target_t module);

/**
 * @brief 检查指定模块是否健康
 * @param timeout_ms 心跳超时阈值(ms)
 * @return 1=健康, 0=异常
 */
int monitor_check_health(monitor_ctx_t* ctx, monitor_target_t module, int timeout_ms);

/**
 * @brief 执行一轮全模块健康检查
 * @return 异常模块数量
 */
int monitor_check_all(monitor_ctx_t* ctx);

/* ============================================================================
 * 恢复策略
 * ============================================================================ */

/**
 * @brief 触发指定模块的自动恢复流程
 * @param module   目标模块
 * @param error    触发恢复的错误码
 * @return 执行的恢复动作
 */
recovery_action_t monitor_trigger_recovery(monitor_ctx_t* ctx,
                                            monitor_target_t module,
                                            error_code_t error);

/**
 * @brief 获取模块连续失败次数
 */
int monitor_get_fail_count(monitor_ctx_t* ctx, monitor_target_t module);

/**
 * @brief 重置模块连续失败计数
 */
void monitor_reset_fail_count(monitor_ctx_t* ctx, monitor_target_t module);

/* ============================================================================
 * 日志 & 统计
 * ============================================================================ */

void monitor_log_event(monitor_ctx_t* ctx, alert_level_t level,
                        monitor_target_t module, const char* fmt, ...);

const system_stats_t* monitor_get_stats(monitor_ctx_t* ctx);
uint64_t monitor_get_uptime_sec(monitor_ctx_t* ctx);

#endif /* MONITOR_MODULE_H */
