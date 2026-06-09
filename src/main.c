/**
 * @file    main.c
 * @brief   边缘网关系统入口 & 模拟测试程序
 *
 * 两种运行模式:
 *   1. 真实模式: 连接实际的 Modbus 设备和 MQTT Broker
 *   2. 模拟模式: 使用虚拟设备配置，连接本地 Mosquitto 进行测试
 *
 * 编译: make && ./edge_gateway [sim|real]
 */

#include "edge_gateway.h"
#include <signal.h>

static edge_gateway_t g_gateway;

/* ============================================================================
 * 信号处理 — 优雅退出
 * ============================================================================ */

static void signal_handler(int sig) {
    (void)sig;
    printf("\n\n>>> Received signal %d, shutting down...\n", sig);
    g_gateway.running = 0;
}

/* ============================================================================
 * 模拟设备配置 (用于测试)
 * ============================================================================ */

static device_config_t sim_devices[] = {
    {
        .slave_addr       = 1,
        .device_id        = "TEMP_001",
        .device_name      = "车间温度传感器A",
        .data_type        = "temperature",
        .unit             = "℃",
        .reg_type         = REG_HOLDING,
        .reg_start        = 0,
        .reg_count        = 1,
        .format           = DTYPE_INT16,
        .scale            = 0.1,
        .offset           = 0.0,
        .poll_interval_ms = 2000,
        .retry_count      = 2,
        .timeout_ms       = 1000,
    },
    {
        .slave_addr       = 1,
        .device_id        = "HUMID_001",
        .device_name      = "车间湿度传感器A",
        .data_type        = "humidity",
        .unit             = "%RH",
        .reg_type         = REG_HOLDING,
        .reg_start        = 1,
        .reg_count        = 1,
        .format           = DTYPE_INT16,
        .scale            = 0.1,
        .offset           = 0.0,
        .poll_interval_ms = 2000,
        .retry_count      = 2,
        .timeout_ms       = 1000,
    },
    {
        .slave_addr       = 2,
        .device_id        = "PRESS_001",
        .device_name      = "管道压力传感器A",
        .data_type        = "pressure",
        .unit             = "kPa",
        .reg_type         = REG_INPUT,
        .reg_start        = 0,
        .reg_count        = 2,
        .format           = DTYPE_FLOAT32,
        .scale            = 1.0,
        .offset           = 0.0,
        .poll_interval_ms = 3000,
        .retry_count      = 2,
        .timeout_ms       = 1000,
    },
    {
        .slave_addr       = 3,
        .device_id        = "FLOW_001",
        .device_name      = "流量计A",
        .data_type        = "flow_rate",
        .unit             = "m³/h",
        .reg_type         = REG_HOLDING,
        .reg_start        = 100,
        .reg_count        = 2,
        .format           = DTYPE_FLOAT32,
        .scale            = 1.0,
        .offset           = 0.0,
        .poll_interval_ms = 5000,
        .retry_count      = 3,
        .timeout_ms       = 1500,
    },
};

/* ============================================================================
 * GUI 回调示例 (测试用)
 * ============================================================================ */

static void test_data_callback(const sensor_data_t* data, int count,
                                void* user_data) {
    (void)user_data;
    for (int i = 0; i < count; i++) {
        printf("  [GUI] Data: %s = %.2f %s (%s)\n",
               data[i].device_name, data[i].data_value,
               data[i].unit, data[i].data_type);
    }
}

static void test_status_callback(int module, int state,
                                  const char* message, void* user_data) {
    (void)user_data;
    static const char* mod_names[] = {"Modbus","MQTT","Cache","Thread","System"};
    const char* name = (module < 5) ? mod_names[module] : "?";
    printf("  [GUI] Status: %s → state=%d msg=%s\n", name, state, message);
}

static void test_alert_callback(int level, const char* module,
                                 const char* message, void* user_data) {
    (void)user_data;
    static const char* levels[] = {"INFO","WARN","CRIT","FATAL"};
    const char* lv = (level < 4) ? levels[level] : "?";
    printf("  [GUI] Alert[%s] %s: %s\n", lv, module, message);
}

/* ============================================================================
 * 主函数
 * ============================================================================ */

int main(int argc, char* argv[]) {
    int sim_mode = 1;  /* 默认模拟模式 */

    if (argc > 1 && strcmp(argv[1], "real") == 0) {
        sim_mode = 0;
    }

    printf("\n");
    printf("╔══════════════════════════════════════════════════════╗\n");
    printf("║   工业物联网边缘智能网关  v%s                      ║\n", GATEWAY_VERSION);
    printf("║   Edge Gateway System                                ║\n");
    printf("║   Mode: %s                                      ║\n",
           sim_mode ? "SIMULATION" : "PRODUCTION");
    printf("╚══════════════════════════════════════════════════════╝\n\n");

    /* 注册信号处理 */
    signal(SIGINT,  signal_handler);
    signal(SIGTERM, signal_handler);

    /* 初始化日志 */
    log_set_level(LOG_LEVEL_INFO);

    /* ====================================================================
     * 填充网关配置
     * ==================================================================== */

    memset(&g_gateway, 0, sizeof(g_gateway));

    if (sim_mode) {
        /* ---- 模拟模式: 使用本地 TCP ---- */
        g_gateway.modbus_mode   = MODBUS_TCP;
        safe_strcpy(g_gateway.modbus_device, "127.0.0.1",
                    sizeof(g_gateway.modbus_device));
        g_gateway.modbus_param  = 502;   /* Modbus TCP 端口 */
        g_gateway.devices       = sim_devices;
        g_gateway.device_count  = sizeof(sim_devices) / sizeof(sim_devices[0]);

        /* MQTT — 连接本地 Mosquitto */
        safe_strcpy(g_gateway.mqtt_config.broker_url, "127.0.0.1",
                    sizeof(g_gateway.mqtt_config.broker_url));
        g_gateway.mqtt_config.broker_port  = 1883;
        safe_strcpy(g_gateway.mqtt_config.client_id, "edge_gateway_001",
                    sizeof(g_gateway.mqtt_config.client_id));
        safe_strcpy(g_gateway.mqtt_config.gateway_id, "GW001",
                    sizeof(g_gateway.mqtt_config.gateway_id));
        g_gateway.mqtt_config.keepalive_sec = 60;
        g_gateway.mqtt_config.qos           = 1;

        /* 缓存数据库 */
        safe_strcpy(g_gateway.cache_db_path, "./gateway_cache.db",
                    sizeof(g_gateway.cache_db_path));

    } else {
        /* ---- 生产模式: 使用串口 RTU 和远程 Broker ---- */
        g_gateway.modbus_mode   = MODBUS_RTU;
        safe_strcpy(g_gateway.modbus_device, "/dev/ttyS0",
                    sizeof(g_gateway.modbus_device));
        g_gateway.modbus_param  = 9600;  /* 波特率 */
        /* TODO: 从配置文件加载设备列表 */
        g_gateway.devices       = NULL;
        g_gateway.device_count  = 0;

        safe_strcpy(g_gateway.mqtt_config.broker_url, "mqtt.example.com",
                    sizeof(g_gateway.mqtt_config.broker_url));
        g_gateway.mqtt_config.broker_port  = 8883;
        safe_strcpy(g_gateway.mqtt_config.client_id, "edge_gateway_prod",
                    sizeof(g_gateway.mqtt_config.client_id));
        safe_strcpy(g_gateway.mqtt_config.gateway_id, "GW-PROD-001",
                    sizeof(g_gateway.mqtt_config.gateway_id));
        g_gateway.mqtt_config.keepalive_sec = 30;
        g_gateway.mqtt_config.qos           = 1;
        g_gateway.mqtt_config.use_tls       = 1;

        safe_strcpy(g_gateway.cache_db_path, "/data/gateway_cache.db",
                    sizeof(g_gateway.cache_db_path));
    }

    /* 线程配置 */
    g_gateway.thread_config.collect_interval_ms   = 2000;
    g_gateway.thread_config.mqtt_loop_interval_ms = 100;
    g_gateway.thread_config.storage_interval_ms   = 5000;
    g_gateway.thread_config.heartbeat_interval_ms = 15000;
    g_gateway.thread_config.retransmit_interval_ms = 30000;
    g_gateway.thread_config.watchdog_interval_ms   = 5000;

    /* 日志 */
    safe_strcpy(g_gateway.log_path, sim_mode ? "./gateway.log"
                                              : "/var/log/gateway.log",
                sizeof(g_gateway.log_path));

    /* ====================================================================
     * 初始化 & 启动
     * ==================================================================== */

    error_code_t err = edge_gateway_init(&g_gateway);
    if (err != ERR_OK) {
        printf("FATAL: Gateway init failed: %s\n", error_str(err));
        return 1;
    }

    /* 注册 GUI 回调 (测试) */
    if (g_gateway.gui) {
        gui_register_data_callback(g_gateway.gui, test_data_callback, NULL);
        gui_register_status_callback(g_gateway.gui, test_status_callback, NULL);
        gui_register_alert_callback(g_gateway.gui, test_alert_callback, NULL);
    }

    err = edge_gateway_start(&g_gateway);
    if (err != ERR_OK) {
        printf("FATAL: Gateway start failed: %s\n", error_str(err));
        edge_gateway_stop(&g_gateway);
        return 1;
    }

    printf("Gateway running. Press Ctrl+C to stop.\n\n");

    /* ====================================================================
     * 主循环 — 定期打印统计
     * ==================================================================== */

    int tick = 0;
    while (g_gateway.running) {
        sleep_ms(5000);  /* 每 5 秒输出一次统计 */

        const system_stats_t* stats = edge_gateway_get_stats(&g_gateway);
        if (stats) {
            printf("\n─── System Stats (t=%d) ───\n", ++tick);
            printf("  Uptime:       %lu sec\n",
                   (unsigned long)stats->uptime_sec);
            printf("  Modbus:       %s | collect=%lu ok=%lu fail=%lu (%.1f%%)\n",
                   stats->modbus_connected ? "●" : "○",
                   (unsigned long)stats->collect_total,
                   (unsigned long)stats->collect_success,
                   (unsigned long)stats->collect_fail,
                   stats->collect_success_rate);
            printf("  MQTT:         %s | publish=%lu ok=%lu fail=%lu (%.1f%%) | reconnect=%lu\n",
                   stats->mqtt_connected ? "●" : "○",
                   (unsigned long)stats->mqtt_publish_total,
                   (unsigned long)stats->mqtt_publish_success,
                   (unsigned long)stats->mqtt_publish_fail,
                   stats->mqtt_success_rate,
                   (unsigned long)stats->mqtt_reconnect_count);
            printf("  Cache:        pending=%d | stored=%lu sent=%lu\n",
                   stats->cache_pending_count,
                   (unsigned long)stats->cache_total_stored,
                   (unsigned long)stats->cache_total_sent);
            printf("  Threads:      collect=%s mqtt=%s storage=%s\n",
                   stats->thread_collect_running ? "●" : "○",
                   stats->thread_mqtt_running    ? "●" : "○",
                   stats->thread_storage_running ? "●" : "○");
        }

        /* 每 30 秒发布一次状态 */
        if (tick % 6 == 0 && stats) {
            mqtt_publish_status(g_gateway.mqtt, stats);
        }
    }

    /* ====================================================================
     * 停止
     * ==================================================================== */

    edge_gateway_stop(&g_gateway);

    printf("\nGateway exited cleanly.\n");
    return 0;
}
