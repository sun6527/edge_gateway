/**
 * @file    gui_interface.c
 * @brief   GUI 通信接口实现
 *
 * 为 Qt C++ 界面提供纯 C 的外部接口。
 * 内部维护独立分发线程，从数据队列中拉取数据并通过回调推送到 GUI 层。
 *
 * Qt C++ 侧典型写法:
 *   extern "C" {
 *     #include "gui_interface.h"
 *   }
 *   // MyMainWindow 构造函数中:
 *   gui_init(data_queue, cmd_queue);
 *   gui_register_data_callback([](const sensor_data_t* d, int n, void* self) {
 *       auto* win = static_cast<MyMainWindow*>(self);
 *       QMetaObject::invokeMethod(win, [win, ...] { ... });  // 切回 UI 线程
 *   }, this);
 */

#include "gui_interface.h"

/* ============================================================================
 * 内部结构定义
 * ============================================================================ */

struct gui_ctx {
    /* 消息队列引用 */
    msg_queue_t*  data_queue;
    msg_queue_t*  cmd_queue;

    /* 回调注册 */
    gui_data_callback_t    data_cb;
    void*                  data_cb_user;

    gui_status_callback_t  status_cb;
    void*                  status_cb_user;

    gui_alert_callback_t   alert_cb;
    void*                  alert_cb_user;

    /* 分发线程 */
    pthread_t      dispatch_thread;
    volatile int   running;
    int            dispatch_interval_ms;

    /* 实时数据快照 */
    #define GUI_SNAPSHOT_MAX 256
    sensor_data_t  snapshot[GUI_SNAPSHOT_MAX];
    int            snapshot_count;
    pthread_mutex_t snapshot_mutex;

    /* 系统状态 */
    system_stats_t sys_status;
    pthread_mutex_t status_mutex;
};

/* ============================================================================
 * 分发线程 — 从数据队列拉数据，通过回调推送到 GUI
 * ============================================================================ */

static void* gui_dispatch_thread(void* arg) {
    gui_ctx_t* ctx = (gui_ctx_t*)arg;

    LOG_INFO("GUI", "dispatch thread started, interval=%dms",
             ctx->dispatch_interval_ms);

    while (ctx->running) {
        /* 从数据队列取数据 */
        size_t data_size;
        int    msg_type;
        sensor_data_t* sdata = (sensor_data_t*)msg_queue_pop_timeout(
            ctx->data_queue, &data_size, &msg_type, 200);

        if (sdata) {
            switch (msg_type) {
            case 1: /* MSG_TYPE_SENSOR_DATA */ {
                /* 更新快照 */
                pthread_mutex_lock(&ctx->snapshot_mutex);

                /* 查找并更新同一设备的数据 */
                int found = 0;
                for (int i = 0; i < ctx->snapshot_count; i++) {
                    if (strcmp(ctx->snapshot[i].device_id,
                               sdata->device_id) == 0) {
                        memcpy(&ctx->snapshot[i], sdata, sizeof(sensor_data_t));
                        found = 1;
                        break;
                    }
                }
                if (!found && ctx->snapshot_count < GUI_SNAPSHOT_MAX) {
                    memcpy(&ctx->snapshot[ctx->snapshot_count],
                           sdata, sizeof(sensor_data_t));
                    ctx->snapshot_count++;
                }

                pthread_mutex_unlock(&ctx->snapshot_mutex);

                /* 回调通知 GUI (单条数据) */
                if (ctx->data_cb) {
                    ctx->data_cb(sdata, 1, ctx->data_cb_user);
                }

                break;
            }
            case 2: /* MSG_TYPE_GUI_COMMAND */
            case 3: /* MSG_TYPE_MQTT_COMMAND */
                /* 指令消息由各自的消费者处理，这里不处理 */
                break;
            default:
                break;
            }

            free(sdata);
        }

        sleep_ms(ctx->dispatch_interval_ms);
    }

    LOG_INFO("GUI", "dispatch thread stopped");
    return NULL;
}

/* ============================================================================
 * 生命周期
 * ============================================================================ */

gui_ctx_t* gui_init(msg_queue_t* data_queue, msg_queue_t* cmd_queue) {
    if (!data_queue || !cmd_queue) {
        LOG_ERROR("GUI", "null queue");
        return NULL;
    }

    gui_ctx_t* ctx = (gui_ctx_t*)calloc(1, sizeof(gui_ctx_t));
    if (!ctx) return NULL;

    ctx->data_queue = data_queue;
    ctx->cmd_queue  = cmd_queue;
    ctx->dispatch_interval_ms = 100;  /* 100ms 分发间隔 */
    ctx->running = 1;
    ctx->snapshot_count = 0;

    pthread_mutex_init(&ctx->snapshot_mutex, NULL);
    pthread_mutex_init(&ctx->status_mutex, NULL);

    /* 启动分发线程 */
    int rc = pthread_create(&ctx->dispatch_thread, NULL,
                             gui_dispatch_thread, ctx);
    if (rc != 0) {
        LOG_ERROR("GUI", "create dispatch thread failed: %s", strerror(rc));
        pthread_mutex_destroy(&ctx->snapshot_mutex);
        pthread_mutex_destroy(&ctx->status_mutex);
        free(ctx);
        return NULL;
    }

    LOG_INFO("GUI", "initialized");
    return ctx;
}

void gui_shutdown(gui_ctx_t* ctx) {
    if (!ctx) return;

    ctx->running = 0;
    pthread_join(ctx->dispatch_thread, NULL);

    pthread_mutex_destroy(&ctx->snapshot_mutex);
    pthread_mutex_destroy(&ctx->status_mutex);

    LOG_INFO("GUI", "shutdown");
    free(ctx);
}

/* ============================================================================
 * 回调注册 — 对应 Qt 的 connect()
 * ============================================================================ */

void gui_register_data_callback(gui_ctx_t* ctx, gui_data_callback_t cb,
                                 void* user_data) {
    if (!ctx) return;
    ctx->data_cb      = cb;
    ctx->data_cb_user = user_data;
    LOG_INFO("GUI", "data callback registered");
}

void gui_register_status_callback(gui_ctx_t* ctx, gui_status_callback_t cb,
                                   void* user_data) {
    if (!ctx) return;
    ctx->status_cb      = cb;
    ctx->status_cb_user = user_data;
    LOG_INFO("GUI", "status callback registered");
}

void gui_register_alert_callback(gui_ctx_t* ctx, gui_alert_callback_t cb,
                                  void* user_data) {
    if (!ctx) return;
    ctx->alert_cb      = cb;
    ctx->alert_cb_user = user_data;
    LOG_INFO("GUI", "alert callback registered");
}

/* ============================================================================
 * 指令下发 — GUI -> 底层
 * ============================================================================ */

error_code_t gui_send_command(gui_ctx_t* ctx, const gui_command_t* cmd) {
    if (!ctx || !cmd) return ERR_NULL_POINTER;

    LOG_INFO("GUI", "received command: id=%d type=%s target=%s",
             cmd->cmd_id, cmd->cmd_type, cmd->target);

    /* 将指令推入命令队列，由 MQTT 线程或 Monitor 线程处理 */
    error_code_t err = msg_queue_push(ctx->cmd_queue,
                                       (void*)cmd, sizeof(gui_command_t),
                                       2); /* MSG_TYPE_GUI_COMMAND */

    if (err != ERR_OK) {
        LOG_ERROR("GUI", "push command to queue failed: %s", error_str(err));
    }

    return err;
}

/* ============================================================================
 * 数据查询 — GUI 主动拉取
 * ============================================================================ */

int gui_get_realtime_data(gui_ctx_t* ctx, sensor_data_t* buffer, int max) {
    if (!ctx || !buffer || max <= 0) return 0;

    pthread_mutex_lock(&ctx->snapshot_mutex);

    int count = (ctx->snapshot_count < max) ? ctx->snapshot_count : max;
    if (count > 0) {
        memcpy(buffer, ctx->snapshot, count * sizeof(sensor_data_t));
    }

    pthread_mutex_unlock(&ctx->snapshot_mutex);

    return count;
}

const system_stats_t* gui_get_system_status(gui_ctx_t* ctx) {
    if (!ctx) return NULL;

    pthread_mutex_lock(&ctx->status_mutex);
    /* 返回内部统计指针 (只读, 下次调用可能被更新) */
    pthread_mutex_unlock(&ctx->status_mutex);

    return &ctx->sys_status;
}

int gui_get_cached_count(gui_ctx_t* ctx) {
    if (!ctx) return 0;
    return ctx->sys_status.cache_pending_count;
}
