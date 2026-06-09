/**
 * @file    modbus_module.c
 * @brief   Modbus 工业通信采集模块实现
 *
 * 基于 libmodbus 3.1.x 实现。
 * 编译依赖: libmodbus-dev
 * 链接选项: -lmodbus
 */

#include "modbus_module.h"
#include <modbus/modbus.h>   /* libmodbus */

/* ============================================================================
 * 内部结构定义
 * ============================================================================ */

struct modbus_ctx {
    modbus_t*         mb;               /* libmodbus 句柄 */
    modbus_mode_t     mode;
    char              device[GATEWAY_PATH_MAX];
    int               param;

    /* 设备配置表 */
    device_config_t   devices[MODBUS_MAX_DEVICES];
    int               device_count;

    /* 连接状态 */
    volatile int      connected;
    int               timeout_ms;
    int               retry_count;

    /* 回调 */
    modbus_data_callback_t data_callback;
    void*                  callback_user_data;

    /* 统计 */
    uint64_t          collect_total;
    uint64_t          collect_success;
    uint64_t          collect_fail;
};

/* ============================================================================
 * 内部工具函数
 * ============================================================================ */

/**
 * @brief 将原始 Modbus 寄存器值按格式转换为浮点数
 */
static double modbus_raw_to_double(const uint16_t* regs, int count,
                                    data_format_t format) {
    switch (format) {
    case DTYPE_INT16:
        return (double)((int16_t)regs[0]);

    case DTYPE_UINT16:
        return (double)regs[0];

    case DTYPE_INT32:
        if (count >= 2) {
            int32_t val = ((int32_t)regs[0] << 16) | regs[1];
            return (double)val;
        }
        return (double)((int16_t)regs[0]);

    case DTYPE_UINT32:
        if (count >= 2) {
            uint32_t val = ((uint32_t)regs[0] << 16) | regs[1];
            return (double)val;
        }
        return (double)regs[0];

    case DTYPE_FLOAT32:
        if (count >= 2) {
            uint32_t bits = ((uint32_t)regs[0] << 16) | regs[1];
            float f;
            memcpy(&f, &bits, sizeof(f));
            return (double)f;
        }
        return 0.0;

    case DTYPE_FLOAT64:
        if (count >= 4) {
            uint64_t bits = ((uint64_t)regs[0] << 48) |
                            ((uint64_t)regs[1] << 32) |
                            ((uint64_t)regs[2] << 16) |
                             (uint64_t)regs[3];
            double d;
            memcpy(&d, &bits, sizeof(d));
            return d;
        }
        return 0.0;

    default:
        return (double)((int16_t)regs[0]);
    }
}

/**
 * @brief 根据寄存器类型计算所需寄存器数量
 */
static int get_reg_count_for_format(data_format_t format) {
    switch (format) {
    case DTYPE_INT16:   case DTYPE_UINT16:  return 1;
    case DTYPE_INT32:   case DTYPE_UINT32:
    case DTYPE_FLOAT32:                      return 2;
    case DTYPE_FLOAT64:                      return 4;
    default:                                 return 1;
    }
}

/* ============================================================================
 * 生命周期
 * ============================================================================ */

modbus_ctx_t* modbus_init(modbus_mode_t mode, const char* device, int param) {
    if (!device) {
        LOG_ERROR("MODBUS", "device is NULL");
        return NULL;
    }

    modbus_ctx_t* ctx = (modbus_ctx_t*)calloc(1, sizeof(modbus_ctx_t));
    if (!ctx) {
        LOG_ERROR("MODBUS", "malloc failed for context");
        return NULL;
    }

    ctx->mode       = mode;
    ctx->param      = param;
    ctx->timeout_ms = 1000;    /* 默认1秒超时 */
    ctx->retry_count = 2;      /* 默认重试2次 */
    ctx->connected  = 0;
    safe_strcpy(ctx->device, device, sizeof(ctx->device));

    LOG_INFO("MODBUS", "initialized mode=%d device=%s param=%d",
             mode, device, param);
    return ctx;
}

error_code_t modbus_load_config(modbus_ctx_t* ctx,
                                 const device_config_t* configs, int count) {
    if (!ctx || !configs || count <= 0)
        return ERR_INVALID_PARAM;

    if (count > MODBUS_MAX_DEVICES) {
        LOG_WARN("MODBUS", "device count %d exceeds max %d, truncating",
                 count, MODBUS_MAX_DEVICES);
        count = MODBUS_MAX_DEVICES;
    }

    memcpy(ctx->devices, configs, count * sizeof(device_config_t));
    ctx->device_count = count;

    LOG_INFO("MODBUS", "loaded %d device configs", count);
    return ERR_OK;
}

void modbus_set_data_callback(modbus_ctx_t* ctx,
                               modbus_data_callback_t callback, void* user_data) {
    if (!ctx) return;
    ctx->data_callback      = callback;
    ctx->callback_user_data = user_data;
}

error_code_t modbus_connect(modbus_ctx_t* ctx) {
    if (!ctx) return ERR_NULL_POINTER;

    /* 释放之前的连接 */
    if (ctx->mb) {
        modbus_close(ctx->mb);
        modbus_free(ctx->mb);
        ctx->mb = NULL;
    }

    /* 创建 libmodbus 上下文 */
    if (ctx->mode == MODBUS_TCP) {
        ctx->mb = modbus_new_tcp(ctx->device, ctx->param);
    } else {
        /* MODBUS_RTU — param 是波特率 */
        ctx->mb = modbus_new_rtu(ctx->device, ctx->param, 'N', 8, 1);
    }

    if (!ctx->mb) {
        LOG_ERROR("MODBUS", "modbus_new_* failed: %s", modbus_strerror(errno));
        return ERR_MODBUS_CONNECT;
    }

    /* 设置超时 */
#if LIBMODBUS_VERSION_CHECK(3, 1, 5)
    modbus_set_response_timeout(ctx->mb, ctx->timeout_ms / 1000,
                                 (ctx->timeout_ms % 1000) * 1000);
#else
    {
        struct timeval tv;
        tv.tv_sec  = ctx->timeout_ms / 1000;
        tv.tv_usec = (ctx->timeout_ms % 1000) * 1000;
        modbus_set_response_timeout(ctx->mb, &tv);
    }
#endif

    /* 连接 */
    if (modbus_connect(ctx->mb) == -1) {
        LOG_ERROR("MODBUS", "connect failed: %s", modbus_strerror(errno));
        modbus_free(ctx->mb);
        ctx->mb = NULL;
        return ERR_MODBUS_CONNECT;
    }

    ctx->connected = 1;
    LOG_INFO("MODBUS", "connected to %s", ctx->device);
    return ERR_OK;
}

void modbus_close(modbus_ctx_t* ctx) {
    if (!ctx) return;

    ctx->connected = 0;

    if (ctx->mb) {
        modbus_close(ctx->mb);
        modbus_free(ctx->mb);
        ctx->mb = NULL;
    }

    LOG_INFO("MODBUS", "closed");
    free(ctx);
}

/* ============================================================================
 * 数据采集
 * ============================================================================ */

error_code_t modbus_read_holding_registers(modbus_ctx_t* ctx, int slave,
                                            uint16_t addr, uint16_t count,
                                            uint16_t* dest) {
    if (!ctx || !ctx->mb || !ctx->connected) return ERR_NOT_INITIALIZED;
    if (!dest) return ERR_NULL_POINTER;
    if (count == 0) return ERR_INVALID_PARAM;

    int rc = modbus_set_slave(ctx->mb, slave);
    if (rc == -1) {
        LOG_ERROR("MODBUS", "set_slave(%d) failed: %s", slave,
                  modbus_strerror(errno));
        return ERR_MODBUS_SLAVE_NAK;
    }

    rc = modbus_read_registers(ctx->mb, addr, count, dest);
    if (rc == -1) {
        LOG_ERROR("MODBUS", "read_registers(slv=%d, addr=%d, cnt=%d) failed: %s",
                  slave, addr, count, modbus_strerror(errno));
        return ERR_MODBUS_READ;
    }

    return ERR_OK;
}

error_code_t modbus_read_input_registers(modbus_ctx_t* ctx, int slave,
                                          uint16_t addr, uint16_t count,
                                          uint16_t* dest) {
    if (!ctx || !ctx->mb || !ctx->connected) return ERR_NOT_INITIALIZED;
    if (!dest) return ERR_NULL_POINTER;

    int rc = modbus_set_slave(ctx->mb, slave);
    if (rc == -1) {
        return ERR_MODBUS_SLAVE_NAK;
    }

    rc = modbus_read_input_registers(ctx->mb, addr, count, dest);
    if (rc == -1) {
        return ERR_MODBUS_READ;
    }

    return ERR_OK;
}

error_code_t modbus_read_coils(modbus_ctx_t* ctx, int slave,
                                uint16_t addr, uint16_t count, uint8_t* dest) {
    if (!ctx || !ctx->mb || !ctx->connected) return ERR_NOT_INITIALIZED;
    if (!dest) return ERR_NULL_POINTER;

    int rc = modbus_set_slave(ctx->mb, slave);
    if (rc == -1) {
        return ERR_MODBUS_SLAVE_NAK;
    }

    rc = modbus_read_bits(ctx->mb, addr, count, dest);
    if (rc == -1) {
        return ERR_MODBUS_READ;
    }

    return ERR_OK;
}

error_code_t modbus_write_single_register(modbus_ctx_t* ctx, int slave,
                                           uint16_t addr, uint16_t value) {
    if (!ctx || !ctx->mb || !ctx->connected) return ERR_NOT_INITIALIZED;

    int rc = modbus_set_slave(ctx->mb, slave);
    if (rc == -1) {
        return ERR_MODBUS_SLAVE_NAK;
    }

    rc = modbus_write_register(ctx->mb, addr, value);
    if (rc == -1) {
        return ERR_MODBUS_WRITE;
    }

    return ERR_OK;
}

int modbus_collect_cycle(modbus_ctx_t* ctx) {
    if (!ctx || !ctx->mb || !ctx->connected) return ERR_NOT_INITIALIZED;

    int success_count = 0;

    for (int i = 0; i < ctx->device_count; i++) {
        device_config_t* cfg = &ctx->devices[i];
        sensor_data_t    sdata;
        error_code_t     err;

        ctx->collect_total++;

        /* 计算需要读取的寄存器数 */
        int reg_count = (cfg->reg_count > 0)
                        ? cfg->reg_count
                        : get_reg_count_for_format(cfg->format);

        /* 分配读取缓冲区 */
        uint16_t* reg_buf = (uint16_t*)calloc(reg_count, sizeof(uint16_t));
        if (!reg_buf) {
            ctx->collect_fail++;
            continue;
        }

        /* 按寄存器类型读取 */
        int retry;
        for (retry = 0; retry <= ctx->retry_count; retry++) {
            switch (cfg->reg_type) {
            case REG_HOLDING:
                err = modbus_read_holding_registers(ctx, cfg->slave_addr,
                                                     cfg->reg_start, reg_count,
                                                     reg_buf);
                break;
            case REG_INPUT:
                err = modbus_read_input_registers(ctx, cfg->slave_addr,
                                                   cfg->reg_start, reg_count,
                                                   reg_buf);
                break;
            case REG_COIL:
                err = modbus_read_coils(ctx, cfg->slave_addr,
                                         cfg->reg_start, reg_count,
                                         (uint8_t*)reg_buf);
                break;
            default:
                err = ERR_INVALID_PARAM;
                break;
            }

            if (err == ERR_OK) break;

            /* 重试前短暂等待 */
            if (retry < ctx->retry_count) {
                sleep_ms(50);
            }
        }

        if (err != ERR_OK) {
            ctx->collect_fail++;
            LOG_WARN("MODBUS", "device[%d] %s (slave=%d) read failed after %d retries: %s",
                     i, cfg->device_name, cfg->slave_addr,
                     ctx->retry_count, error_str(err));
            free(reg_buf);
            continue;
        }

        /* 解析数据 */
        double raw_val = modbus_raw_to_double(reg_buf, reg_count, cfg->format);
        free(reg_buf);

        /* 填充 sensor_data_t */
        memset(&sdata, 0, sizeof(sdata));
        safe_strcpy(sdata.device_id,      cfg->device_id,   sizeof(sdata.device_id));
        safe_strcpy(sdata.device_name,    cfg->device_name, sizeof(sdata.device_name));
        sdata.slave_addr     = cfg->slave_addr;
        sdata.register_addr  = cfg->reg_start;
        sdata.register_count = reg_count;
        safe_strcpy(sdata.data_type,      cfg->data_type,  sizeof(sdata.data_type));
        safe_strcpy(sdata.unit,           cfg->unit,       sizeof(sdata.unit));
        sdata.data_value     = raw_val * cfg->scale + cfg->offset;
        sdata.quality        = 1;   /* 正常 */
        sdata.timestamp      = timestamp_now_sec();

        ctx->collect_success++;
        success_count++;

        LOG_DEBUG("MODBUS", "device[%d] %s = %.2f %s",
                  i, cfg->device_name, sdata.data_value, sdata.unit);

        /* 触发回调 */
        if (ctx->data_callback) {
            ctx->data_callback(&sdata, ctx->callback_user_data);
        }
    }

    return success_count;
}

/* ============================================================================
 * 状态查询
 * ============================================================================ */

int modbus_is_connected(const modbus_ctx_t* ctx) {
    return ctx ? ctx->connected : 0;
}

int modbus_get_device_count(const modbus_ctx_t* ctx) {
    return ctx ? ctx->device_count : 0;
}

void modbus_set_timeout(modbus_ctx_t* ctx, int timeout_ms) {
    if (ctx) ctx->timeout_ms = timeout_ms;
}

void modbus_set_retry(modbus_ctx_t* ctx, int retry_count) {
    if (ctx) ctx->retry_count = retry_count;
}
