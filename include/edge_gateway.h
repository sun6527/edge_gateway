/**
 * @file    edge_gateway.h
 * @brief   边缘网关系统总控接口
 *
 * 整合所有子模块，提供统一的系统生命周期管理和对外接口。
 */

#ifndef EDGE_GATEWAY_H
#define EDGE_GATEWAY_H

#include "common.h"
#include "modbus_module.h"
#include "mqtt_module.h"
#include "cache_module.h"
#include "thread_manager.h"
#include "monitor_module.h"
#include "gui_interface.h"

/* 网关系统上下文 */
typedef struct {
    modbus_ctx_t*     modbus;
    mqtt_ctx_t*       mqtt;
    cache_ctx_t*      cache;
    thread_mgr_ctx_t* thread_mgr;
    monitor_ctx_t*    monitor;
    gui_ctx_t*        gui;

    /* 配置 */
    modbus_mode_t     modbus_mode;
    char              modbus_device[GATEWAY_PATH_MAX];
    int               modbus_param;
    mqtt_config_t     mqtt_config;
    thread_mgr_config_t thread_config;
    char              cache_db_path[GATEWAY_PATH_MAX];
    char              log_path[GATEWAY_PATH_MAX];

    /* 设备配置 */
    device_config_t*  devices;
    int               device_count;

    /* 运行状态 */
    volatile int      running;
} edge_gateway_t;

/* ============================================================================
 * 系统生命周期
 * ============================================================================ */

/**
 * @brief 初始化整个边缘网关系统
 * @param gw 网关系统结构体 (调用者预先填充配置字段)
 * @return ERR_OK / error code
 */
error_code_t edge_gateway_init(edge_gateway_t* gw);

/**
 * @brief 启动网关 (启动所有线程，开始数据采集)
 */
error_code_t edge_gateway_start(edge_gateway_t* gw);

/**
 * @brief 停止网关 (优雅关闭所有模块)
 */
void edge_gateway_stop(edge_gateway_t* gw);

/**
 * @brief 获取系统运行统计
 */
const system_stats_t* edge_gateway_get_stats(edge_gateway_t* gw);

#endif /* EDGE_GATEWAY_H */
