/**
 * @file    mqtt_module.c
 * @brief   MQTT 云端通信模块实现
 *
 * 基于 Eclipse Mosquitto (libmosquitto) 实现。
 * 编译依赖: libmosquitto-dev / mosquitto-devel
 * 链接选项: -lmosquitto
 */

#include "mqtt_module.h"
#include <mosquitto.h>

/* ============================================================================
 * 内部结构定义
 * ============================================================================ */

struct mqtt_ctx {
    struct mosquitto* mosq;           /* libmosquitto 句柄 */
    mqtt_config_t     config;
    mqtt_state_t      state;

    /* 回调 */
    mqtt_callbacks_t  callbacks;

    /* 重连相关 */
    int               reconnect_delay_ms;   /* 当前重连等待时间 */
    int               reconnect_attempt;    /* 重连尝试次数 */
    int               reconnect_enabled;

    /* 心跳 */
    time_t            last_heartbeat;
    time_t            last_publish;

    /* 统计 */
    uint64_t          publish_total;
    uint64_t          publish_success;
    uint64_t          publish_fail;
    uint64_t          reconnect_count;
};

/* ============================================================================
 * libmosquitto 回调桥接
 * ============================================================================ */

static void on_connect(struct mosquitto* mosq, void* obj, int reason_code) {
    mqtt_ctx_t* ctx = (mqtt_ctx_t*)obj;
    if (!ctx) return;

    mqtt_state_t old_state = ctx->state;

    if (reason_code == 0) {
        ctx->state = MQTT_STATE_CONNECTED;
        ctx->reconnect_attempt = 0;
        ctx->reconnect_delay_ms = ctx->config.reconnect_delay_min_ms;

        LOG_INFO("MQTT", "connected to %s:%d", ctx->config.broker_url,
                 ctx->config.broker_port);

        /* 重连后重新订阅 */
        mosquitto_subscribe(mosq, NULL, ctx->config.topic_cmd_down,
                            ctx->config.qos);

    } else {
        ctx->state = MQTT_STATE_ERROR;
        LOG_ERROR("MQTT", "connect failed, reason=%d (%s)", reason_code,
                  mosquitto_connack_string(reason_code));
    }

    if (ctx->callbacks.on_state) {
        ctx->callbacks.on_state(old_state, ctx->state, ctx->callbacks.user_data);
    }
}

static void on_disconnect(struct mosquitto* mosq, void* obj, int reason_code) {
    mqtt_ctx_t* ctx = (mqtt_ctx_t*)obj;
    if (!ctx) return;

    mqtt_state_t old_state = ctx->state;
    ctx->state = MQTT_STATE_DISCONNECTED;

    LOG_WARN("MQTT", "disconnected, reason=%d", reason_code);

    if (ctx->callbacks.on_state) {
        ctx->callbacks.on_state(old_state, ctx->state, ctx->callbacks.user_data);
    }
}

static void on_publish(struct mosquitto* mosq, void* obj, int mid) {
    mqtt_ctx_t* ctx = (mqtt_ctx_t*)obj;
    if (!ctx) return;

    ctx->publish_success++;
    ctx->last_publish = timestamp_now_sec();
    LOG_DEBUG("MQTT", "publish ack mid=%d", mid);
}

static void on_message(struct mosquitto* mosq, void* obj,
                        const struct mosquitto_message* msg) {
    mqtt_ctx_t* ctx = (mqtt_ctx_t*)obj;
    if (!ctx || !msg) return;

    LOG_INFO("MQTT", "received topic=%s payload=%.*s",
             msg->topic, msg->payloadlen, (char*)msg->payload);

    if (ctx->callbacks.on_command) {
        ctx->callbacks.on_command(msg->topic, (const char*)msg->payload,
                                   msg->payloadlen, ctx->callbacks.user_data);
    }
}

static void on_log(struct mosquitto* mosq, void* obj, int level,
                    const char* str) {
    (void)mosq; (void)obj;
    if (level == MOSQ_LOG_ERR || level == MOSQ_LOG_WARNING) {
        LOG_WARN("MQTT", "[mosquitto] %s", str);
    }
}

/* ============================================================================
 * 生命周期
 * ============================================================================ */

mqtt_ctx_t* mqtt_init(const mqtt_config_t* config, const mqtt_callbacks_t* cbs) {
    if (!config) return NULL;

    /* 全局初始化 (幂等) */
    mosquitto_lib_init();

    mqtt_ctx_t* ctx = (mqtt_ctx_t*)calloc(1, sizeof(mqtt_ctx_t));
    if (!ctx) return NULL;

    /* 拷贝配置 */
    memcpy(&ctx->config, config, sizeof(mqtt_config_t));

    /* 拷贝回调 */
    if (cbs) {
        memcpy(&ctx->callbacks, cbs, sizeof(mqtt_callbacks_t));
    }

    /* 设置默认值 */
    if (ctx->config.broker_port == 0)
        ctx->config.broker_port = 1883;
    if (ctx->config.keepalive_sec == 0)
        ctx->config.keepalive_sec = 60;
    if (ctx->config.qos == 0)
        ctx->config.qos = 1;
    if (ctx->config.reconnect_delay_min_ms == 0)
        ctx->config.reconnect_delay_min_ms = 1000;
    if (ctx->config.reconnect_delay_max_ms == 0)
        ctx->config.reconnect_delay_max_ms = 60000;
    ctx->config.reconnect_enabled = 1;

    /* 重建 topic */
    if (ctx->config.topic_data_up[0] == '\0')
        snprintf(ctx->config.topic_data_up, GATEWAY_TOPIC_MAX,
                 "gateway/%s/data/up", ctx->config.gateway_id);
    if (ctx->config.topic_cmd_down[0] == '\0')
        snprintf(ctx->config.topic_cmd_down, GATEWAY_TOPIC_MAX,
                 "gateway/%s/cmd/down", ctx->config.gateway_id);
    if (ctx->config.topic_heartbeat[0] == '\0')
        snprintf(ctx->config.topic_heartbeat, GATEWAY_TOPIC_MAX,
                 "gateway/%s/heartbeat", ctx->config.gateway_id);
    if (ctx->config.topic_status[0] == '\0')
        snprintf(ctx->config.topic_status, GATEWAY_TOPIC_MAX,
                 "gateway/%s/status", ctx->config.gateway_id);

    /* 创建 mosquitto 客户端 */
    ctx->mosq = mosquitto_new(ctx->config.client_id, 1, ctx);
    if (!ctx->mosq) {
        LOG_ERROR("MQTT", "mosquitto_new failed: %s", strerror(errno));
        free(ctx);
        return NULL;
    }

    /* 设置回调 */
    mosquitto_connect_callback_set(ctx->mosq, on_connect);
    mosquitto_disconnect_callback_set(ctx->mosq, on_disconnect);
    mosquitto_publish_callback_set(ctx->mosq, on_publish);
    mosquitto_message_callback_set(ctx->mosq, on_message);
    mosquitto_log_callback_set(ctx->mosq, on_log);

    /* 设置 TLS (如需要) */
    if (ctx->config.use_tls) {
        int rc = mosquitto_tls_set(ctx->mosq,
                                    ctx->config.ca_cert,
                                    NULL,
                                    ctx->config.client_cert,
                                    ctx->config.client_key,
                                    NULL);
        if (rc != MOSQ_ERR_SUCCESS) {
            LOG_ERROR("MQTT", "TLS config failed: %s", mosquitto_strerror(rc));
        }
    }

    /* 设置用户名密码 (如需要) */
    if (ctx->config.username[0] != '\0') {
        mosquitto_username_pw_set(ctx->mosq,
                                   ctx->config.username,
                                   ctx->config.password);
    }

    ctx->state            = MQTT_STATE_DISCONNECTED;
    ctx->reconnect_enabled = ctx->config.reconnect_enabled;
    ctx->reconnect_delay_ms = ctx->config.reconnect_delay_min_ms;

    LOG_INFO("MQTT", "initialized client=%s broker=%s:%d",
             ctx->config.client_id, ctx->config.broker_url,
             ctx->config.broker_port);

    return ctx;
}

error_code_t mqtt_connect(mqtt_ctx_t* ctx) {
    if (!ctx || !ctx->mosq) return ERR_NULL_POINTER;

    ctx->state = MQTT_STATE_CONNECTING;
    ctx->last_heartbeat = timestamp_now_sec();

    int rc = mosquitto_connect(ctx->mosq,
                                ctx->config.broker_url,
                                ctx->config.broker_port,
                                ctx->config.keepalive_sec);

    if (rc != MOSQ_ERR_SUCCESS) {
        ctx->state = MQTT_STATE_ERROR;
        LOG_ERROR("MQTT", "connect failed: %s", mosquitto_strerror(rc));
        return ERR_MQTT_CONNECT;
    }

    /* 启动网络循环 (非阻塞) */
    rc = mosquitto_loop_start(ctx->mosq);
    if (rc != MOSQ_ERR_SUCCESS) {
        ctx->state = MQTT_STATE_ERROR;
        LOG_ERROR("MQTT", "loop_start failed: %s", mosquitto_strerror(rc));
        return ERR_MQTT_CONNECT;
    }

    return ERR_OK;
}

void mqtt_disconnect(mqtt_ctx_t* ctx) {
    if (!ctx) return;

    if (ctx->mosq) {
        mosquitto_loop_stop(ctx->mosq, 0);
        mosquitto_disconnect(ctx->mosq);
        mosquitto_destroy(ctx->mosq);
        ctx->mosq = NULL;
    }

    ctx->state = MQTT_STATE_DISCONNECTED;
    LOG_INFO("MQTT", "disconnected and destroyed");
    free(ctx);
}

/* ============================================================================
 * 数据通信
 * ============================================================================ */

error_code_t mqtt_publish(mqtt_ctx_t* ctx, const char* topic,
                           const char* payload, int len, int qos) {
    if (!ctx || !ctx->mosq) return ERR_NULL_POINTER;
    if (!topic || !payload) return ERR_NULL_POINTER;
    if (len <= 0) len = (int)strlen(payload);

    if (ctx->state != MQTT_STATE_CONNECTED) {
        ctx->publish_fail++;
        return ERR_MQTT_DISCONNECTED;
    }

    if (qos < 0) qos = ctx->config.qos;

    ctx->publish_total++;
    int mid;
    int rc = mosquitto_publish(ctx->mosq, &mid, topic, len, payload, qos, 0);

    if (rc != MOSQ_ERR_SUCCESS) {
        ctx->publish_fail++;
        LOG_WARN("MQTT", "publish failed topic=%s: %s", topic,
                 mosquitto_strerror(rc));
        return ERR_MQTT_PUBLISH;
    }

    LOG_DEBUG("MQTT", "published mid=%d topic=%s len=%d", mid, topic, len);
    return ERR_OK;
}

error_code_t mqtt_publish_data(mqtt_ctx_t* ctx, const sensor_data_t* data) {
    if (!ctx || !data) return ERR_NULL_POINTER;

    char payload[GATEWAY_PAYLOAD_MAX];
    int len = snprintf(payload, sizeof(payload),
        "{\"device_id\":\"%s\",\"device_name\":\"%s\",\"data_type\":\"%s\","
        "\"value\":%.4f,\"unit\":\"%s\",\"quality\":%d,\"timestamp\":%ld}",
        data->device_id, data->device_name, data->data_type,
        data->data_value, data->unit, data->quality, (long)data->timestamp);

    return mqtt_publish(ctx, ctx->config.topic_data_up, payload, len, -1);
}

error_code_t mqtt_publish_status(mqtt_ctx_t* ctx, const system_stats_t* stats) {
    if (!ctx || !stats) return ERR_NULL_POINTER;

    char payload[GATEWAY_PAYLOAD_MAX];
    int len = snprintf(payload, sizeof(payload),
        "{\"uptime_sec\":%lu,\"collect_success_rate\":%.2f,"
        "\"mqtt_success_rate\":%.2f,\"cache_pending\":%d,"
        "\"modbus_connected\":%d,\"mqtt_connected\":%d}",
        (unsigned long)stats->uptime_sec,
        stats->collect_success_rate,
        stats->mqtt_success_rate,
        stats->cache_pending_count,
        stats->modbus_connected,
        stats->mqtt_connected);

    return mqtt_publish(ctx, ctx->config.topic_status, payload, len, -1);
}

error_code_t mqtt_subscribe(mqtt_ctx_t* ctx, const char* topic, int qos) {
    if (!ctx || !ctx->mosq) return ERR_NULL_POINTER;

    int rc = mosquitto_subscribe(ctx->mosq, NULL, topic, qos);
    if (rc != MOSQ_ERR_SUCCESS) {
        LOG_ERROR("MQTT", "subscribe failed topic=%s: %s", topic,
                  mosquitto_strerror(rc));
        return ERR_MQTT_SUBSCRIBE;
    }

    LOG_INFO("MQTT", "subscribed topic=%s qos=%d", topic, qos);
    return ERR_OK;
}

/* ============================================================================
 * 心跳 & 重连
 * ============================================================================ */

error_code_t mqtt_heartbeat(mqtt_ctx_t* ctx) {
    if (!ctx || !ctx->mosq) return ERR_NULL_POINTER;

    if (ctx->state != MQTT_STATE_CONNECTED) {
        return ERR_MQTT_DISCONNECTED;
    }

    ctx->last_heartbeat = timestamp_now_sec();

    char payload[128];
    int len = snprintf(payload, sizeof(payload),
        "{\"status\":\"alive\",\"timestamp\":%ld,\"gateway_id\":\"%s\"}",
        (long)ctx->last_heartbeat, ctx->config.gateway_id);

    return mqtt_publish(ctx, ctx->config.topic_heartbeat, payload, len, 0);
}

error_code_t mqtt_auto_reconnect(mqtt_ctx_t* ctx) {
    if (!ctx || !ctx->mosq) return ERR_NULL_POINTER;
    if (!ctx->reconnect_enabled) return ERR_OK;
    if (ctx->state == MQTT_STATE_CONNECTED ||
        ctx->state == MQTT_STATE_CONNECTING) return ERR_OK;

    ctx->state = MQTT_STATE_RECONNECTING;
    ctx->reconnect_count++;

    LOG_INFO("MQTT", "attempting reconnect #%d (delay=%dms)",
             ctx->reconnect_attempt + 1, ctx->reconnect_delay_ms);

    /* 等待指数退避时间 */
    sleep_ms(ctx->reconnect_delay_ms);

    /* 先断开旧连接 */
    mosquitto_disconnect(ctx->mosq);

    /* 重新连接 */
    int rc = mosquitto_connect(ctx->mosq,
                                ctx->config.broker_url,
                                ctx->config.broker_port,
                                ctx->config.keepalive_sec);

    if (rc == MOSQ_ERR_SUCCESS) {
        mosquitto_loop_start(ctx->mosq);
        ctx->reconnect_attempt = 0;
        ctx->reconnect_delay_ms = ctx->config.reconnect_delay_min_ms;
        ctx->state = MQTT_STATE_CONNECTING;
        LOG_INFO("MQTT", "reconnect initiated successfully");
        return ERR_OK;
    }

    /* 指数退避 */
    ctx->reconnect_attempt++;
    ctx->reconnect_delay_ms *= 2;
    if (ctx->reconnect_delay_ms > ctx->config.reconnect_delay_max_ms) {
        ctx->reconnect_delay_ms = ctx->config.reconnect_delay_max_ms;
    }

    LOG_WARN("MQTT", "reconnect failed: %s (next delay=%dms)",
             mosquitto_strerror(rc), ctx->reconnect_delay_ms);

    return ERR_MQTT_CONNECT;
}

int mqtt_get_reconnect_delay(const mqtt_ctx_t* ctx) {
    if (!ctx || !ctx->reconnect_enabled) return 0;
    if (ctx->state == MQTT_STATE_CONNECTED) return 0;
    return ctx->reconnect_delay_ms;
}

/* ============================================================================
 * 状态查询
 * ============================================================================ */

mqtt_state_t mqtt_get_state(const mqtt_ctx_t* ctx) {
    return ctx ? ctx->state : MQTT_STATE_DISCONNECTED;
}

int mqtt_is_connected(const mqtt_ctx_t* ctx) {
    return ctx && ctx->state == MQTT_STATE_CONNECTED;
}

void mqtt_loop_forever(mqtt_ctx_t* ctx) {
    if (ctx && ctx->mosq) {
        mosquitto_loop_forever(ctx->mosq, -1, 1);
    }
}

int mqtt_loop_once(mqtt_ctx_t* ctx) {
    if (ctx && ctx->mosq) {
        return mosquitto_loop(ctx->mosq, 0, 1);
    }
    return -1;
}
