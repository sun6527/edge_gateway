/**
 * @file    thread_manager.h
 * @brief   多线程业务处理模块
 *
 * 基于 pthread 构建三条核心业务线程:
 *   1. 数据采集线程 — 周期轮询 Modbus 设备
 *   2. MQTT 通信线程 — 数据上报 & 云端指令接收
 *   3. 数据存储线程 — 写 SQLite 缓存 & 补传管理
 *
 * 通过线程安全消息队列实现模块间解耦通信。
 */

#ifndef THREAD_MANAGER_H
#define THREAD_MANAGER_H

#include "common.h"
#include "modbus_module.h"
#include "mqtt_module.h"
#include "cache_module.h"
#include "monitor_module.h"

/* 线程管理器上下文 */
typedef struct thread_mgr_ctx thread_mgr_ctx_t;

/* 线程管理器配置 */
typedef struct {
    int collect_interval_ms;    /* 采集周期 (毫秒) */
    int mqtt_loop_interval_ms;  /* MQTT 网络循环间隔 */
    int storage_interval_ms;    /* 存储落盘间隔 */
    int heartbeat_interval_ms;  /* 心跳间隔 */
    int retransmit_interval_ms; /* 补传检查间隔 */
    int watchdog_interval_ms;   /* 看门狗检查间隔 */
} thread_mgr_config_t;

/* ============================================================================
 * 生命周期
 * ============================================================================ */

/**
 * @brief 初始化线程管理器
 * @param config      线程配置
 * @param modbus_ctx  Modbus 模块上下文 (需已初始化)
 * @param mqtt_ctx    MQTT 模块上下文 (需已初始化)
 * @param cache_ctx   缓存模块上下文 (需已初始化)
 * @param monitor_ctx 监控模块上下文 (需已初始化)
 * @return 上下文, NULL=失败
 */
thread_mgr_ctx_t* thread_mgr_init(const thread_mgr_config_t* config,
                                   modbus_ctx_t*  modbus_ctx,
                                   mqtt_ctx_t*    mqtt_ctx,
                                   cache_ctx_t*   cache_ctx,
                                   monitor_ctx_t* monitor_ctx);

/**
 * @brief 启动所有工作线程
 * @return ERR_OK / error code
 */
error_code_t thread_mgr_start(thread_mgr_ctx_t* ctx);

/**
 * @brief 优雅停止所有线程 (等待各线程安全退出)
 */
void thread_mgr_stop(thread_mgr_ctx_t* ctx);

/* ============================================================================
 * 消息队列
 * ============================================================================ */

/**
 * @brief 获取数据队列 (供外部推送数据或 GUI 接口监听)
 */
msg_queue_t* thread_mgr_get_data_queue(thread_mgr_ctx_t* ctx);

/**
 * @brief 获取指令队列 (供 GUI 下发指令)
 */
msg_queue_t* thread_mgr_get_cmd_queue(thread_mgr_ctx_t* ctx);

/* ============================================================================
 * 运行状态
 * ============================================================================ */

/**
 * @brief 获取系统运行统计
 */
const system_stats_t* thread_mgr_get_stats(thread_mgr_ctx_t* ctx);

/**
 * @brief 暂停 / 恢复指定线程
 * @param thread_id  0=采集, 1=MQTT, 2=存储
 * @param pause      1=暂停, 0=恢复
 */
error_code_t thread_mgr_pause_thread(thread_mgr_ctx_t* ctx, int thread_id, int pause);

#endif /* THREAD_MANAGER_H */
