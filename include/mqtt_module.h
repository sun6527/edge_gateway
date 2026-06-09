/**
 * @file    mqtt_module.h
 * @brief   MQTT 云端通信模块
 *
 * 基于 libmosquitto 实现 MQTT 数据上报、远程指令接收、
 * 心跳保活及自动重连机制。
 */

#ifndef MQTT_MODULE_H
#define MQTT_MODULE_H

#include "common.h"

/* MQTT 模块上下文 (对外透明) */
typedef struct mqtt_ctx mqtt_ctx_t;

/* MQTT 连接状态 */
typedef enum {
    MQTT_STATE_DISCONNECTED = 0,
    MQTT_STATE_CONNECTING   = 1,
    MQTT_STATE_CONNECTED    = 2,
    MQTT_STATE_RECONNECTING = 3,
    MQTT_STATE_ERROR        = 4,
} mqtt_state_t;

/* 云端指令回调 */
typedef void (*mqtt_cmd_callback_t)(const char* topic, const char* payload,
                                     int payload_len, void* user_data);

/* 连接状态变更回调 */
typedef void (*mqtt_state_callback_t)(mqtt_state_t old_state,
                                       mqtt_state_t new_state, void* user_data);

/* MQTT 事件回调集合 */
typedef struct {
    mqtt_cmd_callback_t   on_command;    /* 收到云端指令 */
    mqtt_state_callback_t on_state;      /* 连接状态变化 */
    void*                  user_data;
} mqtt_callbacks_t;

/* ============================================================================
 * 生命周期
 * ============================================================================ */

/**
 * @brief 初始化 MQTT 客户端
 * @param config 连接配置
 * @param cbs    回调函数集
 * @return 成功返回上下文, 失败返回 NULL
 */
mqtt_ctx_t* mqtt_init(const mqtt_config_t* config, const mqtt_callbacks_t* cbs);

/**
 * @brief 连接到 MQTT Broker
 * @param ctx MQTT 上下文
 * @return ERR_OK / error code
 */
error_code_t mqtt_connect(mqtt_ctx_t* ctx);

/**
 * @brief 断开连接并释放资源
 * @param ctx MQTT 上下文
 */
void mqtt_disconnect(mqtt_ctx_t* ctx);

/* ============================================================================
 * 数据通信
 * ============================================================================ */

/**
 * @brief 发布消息到指定主题
 * @param ctx     MQTT 上下文
 * @param topic   主题
 * @param payload 消息体
 * @param len     消息长度
 * @param qos     服务质量 (0/1/2), -1=使用配置默认值
 * @return ERR_OK / error code
 */
error_code_t mqtt_publish(mqtt_ctx_t* ctx, const char* topic,
                           const char* payload, int len, int qos);

/**
 * @brief 发布传感器数据 (使用配置的 data topic)
 */
error_code_t mqtt_publish_data(mqtt_ctx_t* ctx, const sensor_data_t* data);

/**
 * @brief 发布系统状态
 */
error_code_t mqtt_publish_status(mqtt_ctx_t* ctx, const system_stats_t* stats);

/**
 * @brief 订阅主题
 * @param ctx   MQTT 上下文
 * @param topic 主题
 * @param qos   QoS
 */
error_code_t mqtt_subscribe(mqtt_ctx_t* ctx, const char* topic, int qos);

/* ============================================================================
 * 心跳 & 重连
 * ============================================================================ */

/**
 * @brief 发送心跳包 (需周期性调用，或由线程管理模块自动调用)
 * @param ctx MQTT 上下文
 * @return ERR_OK / error code
 */
error_code_t mqtt_heartbeat(mqtt_ctx_t* ctx);

/**
 * @brief 触发自动重连 (指数退避)
 * @param ctx MQTT 上下文
 * @return ERR_OK / error code
 */
error_code_t mqtt_auto_reconnect(mqtt_ctx_t* ctx);

/**
 * @brief 获取下次重连等待时间(ms)，用于外部定时器调度重连
 * @param ctx MQTT 上下文
 * @return 等待毫秒数, 0=不重连
 */
int mqtt_get_reconnect_delay(const mqtt_ctx_t* ctx);

/* ============================================================================
 * 状态查询
 * ============================================================================ */

mqtt_state_t mqtt_get_state(const mqtt_ctx_t* ctx);
int mqtt_is_connected(const mqtt_ctx_t* ctx);
void mqtt_loop_forever(mqtt_ctx_t* ctx);     /* 阻塞网络循环 */
int  mqtt_loop_once(mqtt_ctx_t* ctx);         /* 单次网络循环(非阻塞) */

#endif /* MQTT_MODULE_H */
