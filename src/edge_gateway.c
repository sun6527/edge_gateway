/**
 * @file    edge_gateway.c
 * @brief   边缘网关系统总控 — 整合所有子模块
 *
 * 提供一站式系统初始化、启动、停止接口。
 * 调用者只需填充 edge_gateway_t 的配置字段，然后依次调用
 * init → start → (运行) → stop。
 */

#include "edge_gateway.h"

/* ============================================================================
 * Modbus 数据回调 — 采集线程每采到一条数据时调用
 * ============================================================================ */

static void on_modbus_data(const sensor_data_t* data, void* user_data) {
    thread_mgr_ctx_t* thread_mgr = (thread_mgr_ctx_t*)user_data;
    if (!thread_mgr || !data) return;

    /* 推入数据队列，供 MQTT 线程、存储线程、GUI 接口消费 */
    msg_queue_t* q = thread_mgr_get_data_queue(thread_mgr);
    if (q) {
        error_code_t err = msg_queue_push(q, (void*)data,
                                           sizeof(sensor_data_t), 1);
        if (err != ERR_OK) {
            LOG_WARN("GATEWAY", "data queue push failed: %s", error_str(err));
        }
    }
}

/* ============================================================================
 * MQTT 状态回调
 * ============================================================================ */

static void on_mqtt_state(mqtt_state_t old_state, mqtt_state_t new_state,
                           void* user_data) {
    (void)old_state;

    static const char* state_names[] = {
        "DISCONNECTED", "CONNECTING", "CONNECTED", "RECONNECTING", "ERROR"
    };

    LOG_INFO("GATEWAY", "MQTT state: %s → %s",
             state_names[old_state], state_names[new_state]);

    /* 可以在此通知 GUI 状态变化 */
    (void)user_data;
}

/* ============================================================================
 * MQTT 云端指令回调
 * ============================================================================ */

static void on_mqtt_command(const char* topic, const char* payload,
                             int payload_len, void* user_data) {
    LOG_INFO("GATEWAY", "received cloud command: topic=%s payload=%.*s",
             topic, payload_len, payload);

    /* 在实际系统中，这里解析指令并执行相应操作。
     * 例如: 重启设备、修改采集频率、远程升级等。
     * 这里将指令推入 cmd_queue 供其他模块处理 */
    thread_mgr_ctx_t* thread_mgr = (thread_mgr_ctx_t*)user_data;
    if (thread_mgr && payload && payload_len > 0) {
        mqtt_command_t cmd;
        safe_strcpy(cmd.topic, topic, sizeof(cmd.topic));
        int copy_len = payload_len < (int)sizeof(cmd.payload) - 1
                       ? payload_len : (int)sizeof(cmd.payload) - 1;
        memcpy(cmd.payload, payload, copy_len);
        cmd.payload[copy_len] = '\0';
        cmd.payload_len = copy_len;

        msg_queue_t* q = thread_mgr_get_cmd_queue(thread_mgr);
        if (q) {
            msg_queue_push(q, &cmd, sizeof(mqtt_command_t), 3);
        }
    }
}

/* ============================================================================
 * 监控恢复回调 — 由 monitor 模块触发
 * ============================================================================ */

static error_code_t on_recovery(monitor_target_t module,
                                  recovery_action_t action, void* user_data) {
    edge_gateway_t* gw = (edge_gateway_t*)user_data;

    LOG_WARN("GATEWAY", "recovery triggered: module=%d action=%d",
             module, action);

    switch (action) {
    case RECOVERY_RETRY:
        return ERR_OK;  /* 上层已重试 */

    case RECOVERY_RECONNECT:
        if (module == MONITOR_MODULE_MODBUS) {
            return modbus_connect(gw->modbus);
        } else if (module == MONITOR_MODULE_MQTT) {
            return mqtt_auto_reconnect(gw->mqtt);
        }
        break;

    case RECOVERY_RESTART_MODULE:
        /* 先关再开 */
        if (module == MONITOR_MODULE_MODBUS) {
            modbus_close(gw->modbus);
            gw->modbus = modbus_init(gw->modbus_mode,
                                      gw->modbus_device,
                                      gw->modbus_param);
            if (gw->modbus) {
                modbus_load_config(gw->modbus, gw->devices, gw->device_count);
                modbus_set_data_callback(gw->modbus, on_modbus_data,
                                          gw->thread_mgr);
                return modbus_connect(gw->modbus);
            }
        } else if (module == MONITOR_MODULE_MQTT) {
            mqtt_disconnect(gw->mqtt);
            gw->mqtt = mqtt_init(&gw->mqtt_config, NULL);
            if (gw->mqtt) {
                return mqtt_connect(gw->mqtt);
            }
        }
        return ERR_MONITOR_RECOVERY;

    case RECOVERY_RESTART_SYSTEM:
        LOG_FATAL("GATEWAY", "system restart requested");
        /* 在生产环境中会调用系统重启命令 */
        break;

    default:
        break;
    }

    return ERR_OK;
}

/* ============================================================================
 * 系统初始化
 * ============================================================================ */

error_code_t edge_gateway_init(edge_gateway_t* gw) {
    if (!gw) return ERR_NULL_POINTER;

    LOG_INFO("GATEWAY", "========================================");
    LOG_INFO("GATEWAY", "Edge Gateway v%s initializing...", GATEWAY_VERSION);
    LOG_INFO("GATEWAY", "========================================");

    /* ---- 1. 初始化监控模块 (最早, 以便记录后续初始化日志) ---- */
    gw->monitor = monitor_init(gw->log_path[0] ? gw->log_path : NULL);
    if (!gw->monitor) {
        LOG_FATAL("GATEWAY", "monitor init failed");
        return ERR_MONITOR_WATCHDOG;
    }

    /* ---- 2. 初始化 Modbus 模块 ---- */
    gw->modbus = modbus_init(gw->modbus_mode, gw->modbus_device,
                              gw->modbus_param);
    if (!gw->modbus) {
        LOG_FATAL("GATEWAY", "modbus init failed");
        return ERR_MODBUS_CONNECT;
    }

    modbus_load_config(gw->modbus, gw->devices, gw->device_count);

    error_code_t err = modbus_connect(gw->modbus);
    if (err != ERR_OK) {
        LOG_WARN("GATEWAY", "modbus connect failed: %s (will retry later)",
                 error_str(err));
        /* 不致命 — 可能设备还没上电, 启动后会自动重连 */
    }

    /* ---- 3. 初始化 MQTT 模块 ---- */
    mqtt_callbacks_t mqtt_cbs = {
        .on_command  = on_mqtt_command,
        .on_state    = on_mqtt_state,
        .user_data   = NULL,  /* 稍后设置 */
    };

    gw->mqtt = mqtt_init(&gw->mqtt_config, &mqtt_cbs);
    if (!gw->mqtt) {
        LOG_FATAL("GATEWAY", "MQTT init failed");
        return ERR_MQTT_CONNECT;
    }

    err = mqtt_connect(gw->mqtt);
    if (err != ERR_OK) {
        LOG_WARN("GATEWAY", "MQTT connect failed: %s (will retry later)",
                 error_str(err));
        /* 不致命 — 网络可能还没通 */
    }

    /* ---- 4. 初始化缓存模块 ---- */
    gw->cache = cache_init(gw->cache_db_path[0] ? gw->cache_db_path
                                                  : "/tmp/gateway_cache.db");
    if (!gw->cache) {
        LOG_FATAL("GATEWAY", "cache init failed");
        return ERR_CACHE_OPEN;
    }

    /* ---- 5. 初始化线程管理器 ---- */
    gw->thread_mgr = thread_mgr_init(&gw->thread_config,
                                      gw->modbus, gw->mqtt,
                                      gw->cache, gw->monitor);
    if (!gw->thread_mgr) {
        LOG_FATAL("GATEWAY", "thread manager init failed");
        return ERR_THREAD_CREATE;
    }

    /* 注册 Modbus 数据回调 (数据 → 队列) */
    modbus_set_data_callback(gw->modbus, on_modbus_data, gw->thread_mgr);

    /* 更新 MQTT 回调的 user_data */
    mqtt_cbs.user_data = gw->thread_mgr;

    /* ---- 6. 注册监控恢复回调 ---- */
    monitor_set_recovery_callback(gw->monitor, on_recovery, gw);

    /* ---- 7. 初始化 GUI 接口 (可选) ---- */
    gw->gui = gui_init(thread_mgr_get_data_queue(gw->thread_mgr),
                        thread_mgr_get_cmd_queue(gw->thread_mgr));
    if (!gw->gui) {
        LOG_WARN("GATEWAY", "GUI interface init failed (non-fatal)");
    }

    LOG_INFO("GATEWAY", "initialization complete");
    return ERR_OK;
}

/* ============================================================================
 * 系统启动 / 停止
 * ============================================================================ */

error_code_t edge_gateway_start(edge_gateway_t* gw) {
    if (!gw || !gw->thread_mgr) return ERR_NOT_INITIALIZED;

    gw->running = 1;

    LOG_INFO("GATEWAY", "starting all threads...");

    /* 启动看门狗 */
    if (gw->monitor) {
        monitor_start_watchdog(gw->monitor, 30000);
    }

    /* 启动业务线程 */
    error_code_t err = thread_mgr_start(gw->thread_mgr);
    if (err != ERR_OK) {
        gw->running = 0;
        return err;
    }

    LOG_INFO("GATEWAY", "system running");
    return ERR_OK;
}

void edge_gateway_stop(edge_gateway_t* gw) {
    if (!gw) return;

    LOG_INFO("GATEWAY", "stopping system...");
    gw->running = 0;

    /* 按依赖顺序关闭 */
    if (gw->thread_mgr) {
        thread_mgr_stop(gw->thread_mgr);
    }

    if (gw->gui) {
        gui_shutdown(gw->gui);
        gw->gui = NULL;
    }

    if (gw->mqtt) {
        mqtt_disconnect(gw->mqtt);
        gw->mqtt = NULL;
    }

    if (gw->modbus) {
        modbus_close(gw->modbus);
        gw->modbus = NULL;
    }

    if (gw->cache) {
        cache_close(gw->cache);
        gw->cache = NULL;
    }

    if (gw->monitor) {
        monitor_close(gw->monitor);
        gw->monitor = NULL;
    }

    LOG_INFO("GATEWAY", "system stopped");
}

/* ============================================================================
 * 统计
 * ============================================================================ */

const system_stats_t* edge_gateway_get_stats(edge_gateway_t* gw) {
    if (!gw || !gw->thread_mgr) return NULL;
    return thread_mgr_get_stats(gw->thread_mgr);
}
