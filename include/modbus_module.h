/**
 * @file    modbus_module.h
 * @brief   Modbus 工业通信采集模块
 *
 * 基于 libmodbus 实现 Modbus RTU/TCP 协议的数据采集，
 * 支持多从站轮询、超时重试、数据格式转换。
 */

#ifndef MODBUS_MODULE_H
#define MODBUS_MODULE_H

#include "common.h"

/* 最大设备配置数量 */
#define MODBUS_MAX_DEVICES 128

/* Modbus 模块内部上下文 (对外透明) */
typedef struct modbus_ctx modbus_ctx_t;

/* 数据采集回调 — 每采集完一个设备的数据后调用 */
typedef void (*modbus_data_callback_t)(const sensor_data_t* data, void* user_data);

/* ============================================================================
 * 生命周期
 * ============================================================================ */

/**
 * @brief 初始化 Modbus 模块
 * @param mode      通信模式 (RTU/TCP)
 * @param device    串口路径(如 /dev/ttyS0) 或 IP 地址
 * @param param     串口波特率 或 TCP 端口号
 * @return 成功返回上下文指针，失败返回 NULL
 */
modbus_ctx_t* modbus_init(modbus_mode_t mode, const char* device, int param);

/**
 * @brief 加载设备配置表
 * @param ctx     Modbus 上下文
 * @param configs 设备配置数组
 * @param count   设备数量
 * @return ERR_OK / error code
 */
error_code_t modbus_load_config(modbus_ctx_t* ctx,
                                 const device_config_t* configs, int count);

/**
 * @brief 注册数据采集回调 (采集到数据后推送)
 * @param ctx       Modbus 上下文
 * @param callback  回调函数
 * @param user_data 用户透传数据
 */
void modbus_set_data_callback(modbus_ctx_t* ctx,
                               modbus_data_callback_t callback, void* user_data);

/**
 * @brief 建立连接
 * @param ctx Modbus 上下文
 * @return ERR_OK / error code
 */
error_code_t modbus_connect(modbus_ctx_t* ctx);

/**
 * @brief 关闭连接并释放资源
 * @param ctx Modbus 上下文
 */
void modbus_close(modbus_ctx_t* ctx);

/* ============================================================================
 * 数据采集
 * ============================================================================ */

/**
 * @brief 读取保持寄存器 (03 功能码)
 * @param ctx       Modbus 上下文
 * @param slave     从站地址
 * @param addr      起始寄存器地址
 * @param count     寄存器数量
 * @param dest      输出缓冲区 (调用者分配, 至少 count*2 字节)
 * @return ERR_OK / error code
 */
error_code_t modbus_read_holding_registers(modbus_ctx_t* ctx, int slave,
                                            uint16_t addr, uint16_t count,
                                            uint16_t* dest);

/**
 * @brief 读取输入寄存器 (04 功能码)
 */
error_code_t modbus_read_input_registers(modbus_ctx_t* ctx, int slave,
                                          uint16_t addr, uint16_t count,
                                          uint16_t* dest);

/**
 * @brief 读取线圈状态 (01 功能码)
 */
error_code_t modbus_read_coils(modbus_ctx_t* ctx, int slave,
                                uint16_t addr, uint16_t count, uint8_t* dest);

/**
 * @brief 写入单个寄存器 (06 功能码)
 */
error_code_t modbus_write_single_register(modbus_ctx_t* ctx, int slave,
                                           uint16_t addr, uint16_t value);

/**
 * @brief 执行一轮全设备数据采集
 *        遍历所有已配置设备，依次采集并触发回调
 * @param ctx Modbus 上下文
 * @return 本轮成功采集的设备数量, <0 表示错误
 */
int modbus_collect_cycle(modbus_ctx_t* ctx);

/* ============================================================================
 * 状态查询
 * ============================================================================ */

int modbus_is_connected(const modbus_ctx_t* ctx);
int modbus_get_device_count(const modbus_ctx_t* ctx);
void modbus_set_timeout(modbus_ctx_t* ctx, int timeout_ms);
void modbus_set_retry(modbus_ctx_t* ctx, int retry_count);

#endif /* MODBUS_MODULE_H */
