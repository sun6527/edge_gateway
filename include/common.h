/**
 * @file    common.h
 * @brief   工业物联网边缘网关 — 公共类型定义
 * @author  Sun Zhuang
 * @date    2025
 *
 * 本文件定义了边缘网关系统中所有模块共享的：
 *   - 错误码
 *   - 核心数据结构
 *   - 日志宏
 *   - 线程安全消息队列
 */

#ifndef COMMON_H
#define COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <time.h>
#include <pthread.h>

/* ============================================================================
 * 编译器 & 平台宏
 * ============================================================================ */

#ifdef __cplusplus
extern "C" {
#endif

#define GATEWAY_VERSION     "1.0.0"
#define GATEWAY_NAME_MAX    64
#define GATEWAY_PATH_MAX    256
#define GATEWAY_TOPIC_MAX   128
#define GATEWAY_PAYLOAD_MAX 4096

/* ============================================================================
 * 错误码 (统一错误码体系)
 * ============================================================================ */

typedef enum {
    /* 通用 */
    ERR_OK                  =  0,
    ERR_UNKNOWN             = -1,
    ERR_NULL_POINTER        = -2,
    ERR_INVALID_PARAM       = -3,
    ERR_MEMORY_ALLOC        = -4,
    ERR_TIMEOUT             = -5,
    ERR_BUFFER_FULL         = -6,
    ERR_NOT_INITIALIZED     = -7,

    /* Modbus 模块 (100 ~ 119) */
    ERR_MODBUS_CONNECT      = -100,
    ERR_MODBUS_READ         = -101,
    ERR_MODBUS_WRITE        = -102,
    ERR_MODBUS_CRC          = -103,
    ERR_MODBUS_TIMEOUT      = -104,
    ERR_MODBUS_SLAVE_NAK    = -105,
    ERR_MODBUS_INVALID_ADDR = -106,
    ERR_MODBUS_DEVICE_GONE  = -107,

    /* MQTT 模块 (120 ~ 139) */
    ERR_MQTT_CONNECT        = -120,
    ERR_MQTT_PUBLISH        = -121,
    ERR_MQTT_SUBSCRIBE      = -122,
    ERR_MQTT_DISCONNECTED   = -123,
    ERR_MQTT_TLS            = -124,
    ERR_MQTT_AUTH           = -125,
    ERR_MQTT_QUEUE_FULL     = -126,

    /* 缓存模块 (140 ~ 159) */
    ERR_CACHE_OPEN          = -140,
    ERR_CACHE_WRITE         = -141,
    ERR_CACHE_READ          = -142,
    ERR_CACHE_FULL          = -143,
    ERR_CACHE_CORRUPT       = -144,

    /* 线程模块 (160 ~ 179) */
    ERR_THREAD_CREATE       = -160,
    ERR_THREAD_JOIN         = -161,
    ERR_THREAD_LOCK         = -162,
    ERR_THREAD_DEADLOCK     = -163,

    /* 监控模块 (180 ~ 199) */
    ERR_MONITOR_WATCHDOG    = -180,
    ERR_MONITOR_RECOVERY    = -181,

} error_code_t;

/* 错误码转字符串 */
static inline const char* error_str(error_code_t code) {
    switch (code) {
    case ERR_OK:                return "OK";
    case ERR_UNKNOWN:           return "Unknown error";
    case ERR_NULL_POINTER:      return "Null pointer";
    case ERR_INVALID_PARAM:     return "Invalid parameter";
    case ERR_MEMORY_ALLOC:      return "Memory allocation failed";
    case ERR_TIMEOUT:           return "Timeout";
    case ERR_BUFFER_FULL:       return "Buffer full";
    case ERR_NOT_INITIALIZED:   return "Not initialized";
    case ERR_MODBUS_CONNECT:    return "Modbus connect failed";
    case ERR_MODBUS_READ:       return "Modbus read failed";
    case ERR_MODBUS_WRITE:      return "Modbus write failed";
    case ERR_MODBUS_CRC:        return "Modbus CRC error";
    case ERR_MODBUS_TIMEOUT:    return "Modbus timeout";
    case ERR_MODBUS_SLAVE_NAK:  return "Modbus slave NAK";
    case ERR_MODBUS_INVALID_ADDR: return "Modbus invalid address";
    case ERR_MODBUS_DEVICE_GONE:  return "Modbus device unresponsive";
    case ERR_MQTT_CONNECT:      return "MQTT connect failed";
    case ERR_MQTT_PUBLISH:      return "MQTT publish failed";
    case ERR_MQTT_SUBSCRIBE:    return "MQTT subscribe failed";
    case ERR_MQTT_DISCONNECTED: return "MQTT disconnected";
    case ERR_MQTT_TLS:          return "MQTT TLS error";
    case ERR_MQTT_AUTH:         return "MQTT authentication failed";
    case ERR_MQTT_QUEUE_FULL:   return "MQTT queue full";
    case ERR_CACHE_OPEN:        return "Cache open failed";
    case ERR_CACHE_WRITE:       return "Cache write failed";
    case ERR_CACHE_READ:        return "Cache read failed";
    case ERR_CACHE_FULL:        return "Cache full";
    case ERR_CACHE_CORRUPT:     return "Cache data corrupt";
    case ERR_THREAD_CREATE:     return "Thread create failed";
    case ERR_THREAD_JOIN:       return "Thread join failed";
    case ERR_THREAD_LOCK:       return "Thread lock failed";
    case ERR_THREAD_DEADLOCK:   return "Thread deadlock detected";
    case ERR_MONITOR_WATCHDOG:  return "Watchdog timeout";
    case ERR_MONITOR_RECOVERY:  return "Recovery failed";
    default:                    return "Unknown";
    }
}

/* ============================================================================
 * 日志系统
 * ============================================================================ */

typedef enum {
    LOG_LEVEL_DEBUG = 0,
    LOG_LEVEL_INFO  = 1,
    LOG_LEVEL_WARN  = 2,
    LOG_LEVEL_ERROR = 3,
    LOG_LEVEL_FATAL = 4,
} log_level_t;

/* 全局日志级别 */
extern log_level_t g_log_level;

/* 日志输出回调 (可注册到文件或 GUI) */
typedef void (*log_output_cb_t)(log_level_t level, const char* module,
                                 const char* file, int line, const char* msg);
extern log_output_cb_t g_log_callback;

void log_set_level(log_level_t level);
void log_set_callback(log_output_cb_t cb);

#define LOG_PRINT(level, module, fmt, ...)                      \
    do {                                                        \
        if ((level) >= g_log_level) {                          \
            char _log_buf[512];                                \
            snprintf(_log_buf, sizeof(_log_buf),               \
                     "[%s] [%s] " fmt,                         \
                     #level, module, ##__VA_ARGS__);           \
            if (g_log_callback) {                               \
                g_log_callback(level, module, __FILE__,        \
                               __LINE__, _log_buf);            \
            } else {                                            \
                fprintf(stderr, "%s:%d %s\n",                  \
                        __FILE__, __LINE__, _log_buf);         \
            }                                                   \
        }                                                       \
    } while (0)

#define LOG_DEBUG(module, ...) LOG_PRINT(LOG_LEVEL_DEBUG, module, __VA_ARGS__)
#define LOG_INFO(module, ...)  LOG_PRINT(LOG_LEVEL_INFO,  module, __VA_ARGS__)
#define LOG_WARN(module, ...)  LOG_PRINT(LOG_LEVEL_WARN,  module, __VA_ARGS__)
#define LOG_ERROR(module, ...) LOG_PRINT(LOG_LEVEL_ERROR, module, __VA_ARGS__)
#define LOG_FATAL(module, ...) LOG_PRINT(LOG_LEVEL_FATAL, module, __VA_ARGS__)

/* ============================================================================
 * 核心数据结构
 * ============================================================================ */

/* ---------- 传感器采集数据 ---------- */
typedef struct {
    char     device_id[GATEWAY_NAME_MAX];   /* 设备唯一标识 */
    char     device_name[GATEWAY_NAME_MAX]; /* 设备名称，如 "温度传感器A" */
    int      slave_addr;                     /* Modbus 从站地址 */
    uint16_t register_addr;                  /* 寄存器起始地址 */
    uint16_t register_count;                 /* 寄存器数量 */
    char     data_type[32];                  /* 数据类型: temperature, humidity, pressure, flow, etc. */
    double   data_value;                     /* 解析后的数值 */
    char     unit[16];                       /* 单位: ℃, %RH, kPa, m³/h */
    int      quality;                        /* 数据质量: 0=无效, 1=正常, 2=可疑 */
    time_t   timestamp;                      /* 采集时间戳 */
    char     reserved[64];                   /* 预留扩展 */
} sensor_data_t;

/* ---------- Modbus 设备配置 ---------- */
typedef enum {
    MODBUS_RTU = 0,
    MODBUS_TCP = 1,
} modbus_mode_t;

typedef enum {
    REG_HOLDING  = 0,   /* 保持寄存器 03功能码 */
    REG_INPUT    = 1,   /* 输入寄存器 04功能码 */
    REG_COIL     = 2,   /* 线圈 01功能码 */
    REG_DISCRETE = 3,   /* 离散输入 02功能码 */
} register_type_t;

typedef enum {
    DTYPE_INT16   = 0,
    DTYPE_UINT16  = 1,
    DTYPE_INT32   = 2,
    DTYPE_UINT32  = 3,
    DTYPE_FLOAT32 = 4,
    DTYPE_FLOAT64 = 5,
} data_format_t;

typedef struct {
    int             slave_addr;              /* 从站地址 1-247 */
    char            device_id[GATEWAY_NAME_MAX];
    char            device_name[GATEWAY_NAME_MAX];
    char            data_type[32];
    char            unit[16];
    register_type_t reg_type;
    uint16_t        reg_start;               /* 寄存器起始地址 */
    uint16_t        reg_count;               /* 寄存器数量 */
    data_format_t   format;                  /* 数据格式 */
    double          scale;                   /* 缩放系数 (默认1.0) */
    double          offset;                  /* 偏移量 (默认0.0) */
    int             poll_interval_ms;        /* 采集间隔(毫秒), 0=默认 */
    int             retry_count;             /* 失败重试次数 */
    int             timeout_ms;              /* 超时(毫秒) */
} device_config_t;

/* ---------- MQTT 连接配置 ---------- */
typedef struct {
    char     broker_url[GATEWAY_PATH_MAX];   /* Broker 地址 */
    int      broker_port;                     /* 端口, 默认1883 */
    char     client_id[GATEWAY_NAME_MAX];     /* 客户端ID */
    char     username[GATEWAY_NAME_MAX];      /* 用户名(可选) */
    char     password[GATEWAY_NAME_MAX];      /* 密码(可选) */
    char     gateway_id[GATEWAY_NAME_MAX];    /* 网关唯一标识 */
    int      keepalive_sec;                   /* KeepAlive 秒数 */
    int      qos;                             /* QoS 0/1/2 */
    int      use_tls;                         /* 是否启用 TLS */
    char     ca_cert[GATEWAY_PATH_MAX];       /* CA证书路径 */
    char     client_cert[GATEWAY_PATH_MAX];   /* 客户端证书路径 */
    char     client_key[GATEWAY_PATH_MAX];    /* 客户端密钥路径 */

    /* Topic 模板 */
    char     topic_data_up[GATEWAY_TOPIC_MAX];    /* 数据上报 */
    char     topic_cmd_down[GATEWAY_TOPIC_MAX];   /* 指令下发 */
    char     topic_heartbeat[GATEWAY_TOPIC_MAX];  /* 心跳 */
    char     topic_status[GATEWAY_TOPIC_MAX];     /* 状态 */

    /* 重连策略 */
    int      reconnect_enabled;               /* 是否启用自动重连 */
    int      reconnect_delay_min_ms;          /* 最小重连间隔 */
    int      reconnect_delay_max_ms;          /* 最大重连间隔(指数退避上限) */
} mqtt_config_t;

/* ---------- 缓存记录 ---------- */
typedef struct {
    int64_t  id;                             /* 自增ID */
    char     device_id[GATEWAY_NAME_MAX];
    char     data_type[32];
    double   data_value;
    char     unit[16];
    time_t   timestamp;
    int      status;                         /* 0=未发送, 1=已发送, 2=发送失败 */
    int      retry_count;
    time_t   created_at;
    time_t   updated_at;
} cache_record_t;

/* ---------- 系统运行统计 ---------- */
typedef struct {
    /* 采集统计 */
    uint64_t collect_total;                  /* 总采集次数 */
    uint64_t collect_success;                /* 成功采集次数 */
    uint64_t collect_fail;                   /* 失败采集次数 */
    double   collect_success_rate;           /* 采集成功率 % */

    /* MQTT 统计 */
    uint64_t mqtt_publish_total;             /* 总发布次数 */
    uint64_t mqtt_publish_success;           /* 成功发布次数 */
    uint64_t mqtt_publish_fail;              /* 失败发布次数 */
    uint64_t mqtt_reconnect_count;           /* 重连次数 */
    double   mqtt_success_rate;              /* 发布成功率 % */

    /* 缓存统计 */
    int      cache_pending_count;            /* 待发送缓存数 */
    uint64_t cache_total_stored;             /* 累计存储条数 */
    uint64_t cache_total_sent;               /* 累计补发条数 */

    /* 系统 */
    time_t   start_time;                     /* 系统启动时间 */
    uint64_t uptime_sec;                     /* 运行时长(秒) */
    int      modbus_connected;               /* Modbus 连接状态 */
    int      mqtt_connected;                 /* MQTT 连接状态 */
    int      thread_collect_running;         /* 采集线程状态 */
    int      thread_mqtt_running;            /* MQTT线程状态 */
    int      thread_storage_running;         /* 存储线程状态 */

} system_stats_t;

/* ---------- GUI 下发的指令 ---------- */
typedef struct {
    int      cmd_id;                          /* 指令ID */
    char     cmd_type[32];                    /* 指令类型: reboot, config_update, force_collect, etc. */
    char     target[GATEWAY_NAME_MAX];        /* 目标设备(空=网关自身) */
    char     params[GATEWAY_PAYLOAD_MAX];     /* 指令参数 JSON */
    time_t   timestamp;
} gui_command_t;

/* ---------- MQTT 云端下发指令 ---------- */
typedef struct {
    char     topic[GATEWAY_TOPIC_MAX];
    char     payload[GATEWAY_PAYLOAD_MAX];
    int      payload_len;
} mqtt_command_t;

/* ============================================================================
 * 线程安全消息队列 (泛型 FIFO)
 * ============================================================================ */

#define MSG_QUEUE_CAPACITY 1024

/* 队列中的消息节点 */
typedef struct msg_node {
    void*              data;        /* 指向实际数据 */
    size_t             data_size;   /* 数据大小 */
    int                msg_type;    /* 消息类型 */
    time_t             timestamp;
    struct msg_node*   next;
} msg_node_t;

/* 消息队列 */
typedef struct {
    msg_node_t*  head;
    msg_node_t*  tail;
    int          count;
    int          capacity;
    pthread_mutex_t mutex;
    pthread_cond_t  cond_not_empty;
    pthread_cond_t  cond_not_full;
    int          blocked;      /* 队列是否可用 */
} msg_queue_t;

/* 消息队列操作 */
msg_queue_t* msg_queue_create(int capacity);
void         msg_queue_destroy(msg_queue_t* q);
int          msg_queue_push(msg_queue_t* q, void* data, size_t data_size, int msg_type);
int          msg_queue_push_timeout(msg_queue_t* q, void* data, size_t data_size,
                                     int msg_type, int timeout_ms);
void*        msg_queue_pop(msg_queue_t* q, size_t* data_size, int* msg_type);
void*        msg_queue_pop_timeout(msg_queue_t* q, size_t* data_size, int* msg_type,
                                    int timeout_ms);
void*        msg_queue_peek(msg_queue_t* q, size_t* data_size, int* msg_type);
int          msg_queue_count(const msg_queue_t* q);
int          msg_queue_is_empty(const msg_queue_t* q);
void         msg_queue_clear(msg_queue_t* q);
void         msg_queue_block(msg_queue_t* q);
void         msg_queue_unblock(msg_queue_t* q);

/* ============================================================================
 * 工具函数
 * ============================================================================ */

/* 获取当前时间戳 (毫秒) */
static inline int64_t timestamp_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* 获取当前时间戳 (秒) */
static inline time_t timestamp_now_sec(void) {
    return time(NULL);
}

/* 线程睡眠 (毫秒) */
static inline void sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* 安全的字符串拷贝 */
static inline char* safe_strcpy(char* dst, const char* src, size_t dst_size) {
    if (!dst || !src || dst_size == 0) return NULL;
    size_t len = strlen(src);
    if (len >= dst_size) len = dst_size - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
    return dst;
}

#ifdef __cplusplus
}
#endif

#endif /* COMMON_H */
