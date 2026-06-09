/**
 * @file    gui_interface.h
 * @brief   GUI 通信接口 — Qt(C++) 与底层 C 模块的桥接层
 *
 * 设计思路:
 *   1. 回调注册 — 模拟 Qt 信号槽，C++ 层注册回调函数
 *   2. 线程安全 — 内部独立线程分发数据，不阻塞底层采集
 *   3. 数据推送 — 实时数据变化时主动回调通知 GUI
 *   4. 指令下发 — GUI 通过统一接口向底层发送控制指令
 *
 * 典型用法 (Qt C++ 侧):
 *   #include "gui_interface.h"
 *   gui_init();
 *   gui_register_data_callback(my_data_handler, this);
 *   gui_register_status_callback(my_status_handler, this);
 *   gui_register_alert_callback(my_alert_handler, this);
 */

#ifndef GUI_INTERFACE_H
#define GUI_INTERFACE_H

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* GUI 接口上下文 */
typedef struct gui_ctx gui_ctx_t;

/* ---------- 回调函数原型 ---------- */

/**
 * @brief 实时数据回调
 *        当有新的传感器数据时，接口层主动调用此回调推送给 GUI
 * @param data  传感器数据数组
 * @param count 数据条数
 * @param user_data 用户注册时透传的指针
 */
typedef void (*gui_data_callback_t)(const sensor_data_t* data, int count,
                                     void* user_data);

/**
 * @brief 状态变更回调
 *        当模块连接状态、线程状态等发生变化时触发
 * @param module   模块标识: 0=Modbus, 1=MQTT, 2=Cache, 3=Thread, 4=System
 * @param state    状态值 (取决于模块)
 * @param message  状态描述文本
 * @param user_data 透传指针
 */
typedef void (*gui_status_callback_t)(int module, int state,
                                       const char* message, void* user_data);

/**
 * @brief 告警回调
 * @param level     0=INFO, 1=WARNING, 2=CRITICAL, 3=FATAL
 * @param module    告警来源模块
 * @param message   告警消息
 * @param user_data 透传指针
 */
typedef void (*gui_alert_callback_t)(int level, const char* module,
                                      const char* message, void* user_data);

/* ============================================================================
 * 生命周期
 * ============================================================================ */

/**
 * @brief 初始化 GUI 接口模块
 * @param data_queue  数据队列 (来自 thread_manager)
 * @param cmd_queue   指令队列 (来自 thread_manager)
 * @return 上下文, NULL=失败
 */
gui_ctx_t* gui_init(msg_queue_t* data_queue, msg_queue_t* cmd_queue);

void gui_shutdown(gui_ctx_t* ctx);

/* ============================================================================
 * 回调注册 — 对应 Qt 的 connect()
 * ============================================================================ */

void gui_register_data_callback(gui_ctx_t* ctx, gui_data_callback_t cb,
                                 void* user_data);
void gui_register_status_callback(gui_ctx_t* ctx, gui_status_callback_t cb,
                                   void* user_data);
void gui_register_alert_callback(gui_ctx_t* ctx, gui_alert_callback_t cb,
                                  void* user_data);

/* ============================================================================
 * 指令下发 — GUI -> 底层
 * ============================================================================ */

/**
 * @brief 从 GUI 下发控制指令到网关底层
 * @param ctx GUI 上下文
 * @param cmd 指令结构体
 * @return ERR_OK / error code
 */
error_code_t gui_send_command(gui_ctx_t* ctx, const gui_command_t* cmd);

/* ============================================================================
 * 数据查询 — GUI 主动拉取
 * ============================================================================ */

/**
 * @brief 获取当前所有设备最新数据快照
 * @param ctx    GUI 上下文
 * @param buffer 输出缓冲区 (调用者分配)
 * @param max    最大条数
 * @return 实际获取条数
 */
int gui_get_realtime_data(gui_ctx_t* ctx, sensor_data_t* buffer, int max);

/**
 * @brief 获取系统完整状态 (供 GUI 仪表盘展示)
 */
const system_stats_t* gui_get_system_status(gui_ctx_t* ctx);

/**
 * @brief 获取缓存中待补传数据数量
 */
int gui_get_cached_count(gui_ctx_t* ctx);

#endif /* GUI_INTERFACE_H */
