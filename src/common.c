/**
 * @file    common.c
 * @brief   公共模块实现 — 日志 & 消息队列
 */

#include "common.h"

/* ============================================================================
 * 日志系统全局变量 & 实现
 * ============================================================================ */

log_level_t    g_log_level    = LOG_LEVEL_INFO;
log_output_cb_t g_log_callback = NULL;

void log_set_level(log_level_t level) {
    g_log_level = level;
}

void log_set_callback(log_output_cb_t cb) {
    g_log_callback = cb;
}

/* ============================================================================
 * 线程安全消息队列实现
 * ============================================================================ */

msg_queue_t* msg_queue_create(int capacity) {
    msg_queue_t* q = (msg_queue_t*)calloc(1, sizeof(msg_queue_t));
    if (!q) return NULL;

    q->capacity = (capacity > 0) ? capacity : MSG_QUEUE_CAPACITY;
    q->count    = 0;
    q->head     = NULL;
    q->tail     = NULL;
    q->blocked  = 0;

    pthread_mutex_init(&q->mutex, NULL);
    pthread_cond_init(&q->cond_not_empty, NULL);
    pthread_cond_init(&q->cond_not_full, NULL);

    return q;
}

void msg_queue_destroy(msg_queue_t* q) {
    if (!q) return;

    pthread_mutex_lock(&q->mutex);

    /* 释放所有节点 */
    msg_node_t* node = q->head;
    while (node) {
        msg_node_t* next = node->next;
        free(node->data);
        free(node);
        node = next;
    }

    pthread_mutex_unlock(&q->mutex);
    pthread_mutex_destroy(&q->mutex);
    pthread_cond_destroy(&q->cond_not_empty);
    pthread_cond_destroy(&q->cond_not_full);
    free(q);
}

int msg_queue_push(msg_queue_t* q, void* data, size_t data_size, int msg_type) {
    return msg_queue_push_timeout(q, data, data_size, msg_type, -1);
}

int msg_queue_push_timeout(msg_queue_t* q, void* data, size_t data_size,
                            int msg_type, int timeout_ms) {
    if (!q || !data || data_size == 0) return ERR_NULL_POINTER;

    pthread_mutex_lock(&q->mutex);

    /* 队列满时等待 */
    while (q->count >= q->capacity && !q->blocked) {
        if (timeout_ms == 0) {
            pthread_mutex_unlock(&q->mutex);
            return ERR_BUFFER_FULL;
        }
        if (timeout_ms > 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec  += timeout_ms / 1000;
            ts.tv_nsec += (timeout_ms % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec  += 1;
                ts.tv_nsec -= 1000000000L;
            }
            int rc = pthread_cond_timedwait(&q->cond_not_full, &q->mutex, &ts);
            if (rc == ETIMEDOUT) {
                pthread_mutex_unlock(&q->mutex);
                return ERR_TIMEOUT;
            }
        } else {
            pthread_cond_wait(&q->cond_not_full, &q->mutex);
        }
    }

    if (q->blocked) {
        pthread_mutex_unlock(&q->mutex);
        return ERR_NOT_INITIALIZED;
    }

    /* 创建新节点 */
    msg_node_t* node = (msg_node_t*)calloc(1, sizeof(msg_node_t));
    if (!node) {
        pthread_mutex_unlock(&q->mutex);
        return ERR_MEMORY_ALLOC;
    }

    node->data = malloc(data_size);
    if (!node->data) {
        free(node);
        pthread_mutex_unlock(&q->mutex);
        return ERR_MEMORY_ALLOC;
    }

    memcpy(node->data, data, data_size);
    node->data_size = data_size;
    node->msg_type  = msg_type;
    node->timestamp = timestamp_now_sec();
    node->next      = NULL;

    /* 尾插 */
    if (q->tail) {
        q->tail->next = node;
        q->tail = node;
    } else {
        q->head = q->tail = node;
    }
    q->count++;

    pthread_cond_signal(&q->cond_not_empty);
    pthread_mutex_unlock(&q->mutex);

    return ERR_OK;
}

void* msg_queue_pop(msg_queue_t* q, size_t* data_size, int* msg_type) {
    return msg_queue_pop_timeout(q, data_size, msg_type, -1);
}

void* msg_queue_pop_timeout(msg_queue_t* q, size_t* data_size, int* msg_type,
                             int timeout_ms) {
    if (!q) return NULL;

    pthread_mutex_lock(&q->mutex);

    /* 队列空时等待 */
    while (q->count == 0 && !q->blocked) {
        if (timeout_ms == 0) {
            pthread_mutex_unlock(&q->mutex);
            return NULL;
        }
        if (timeout_ms > 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec  += timeout_ms / 1000;
            ts.tv_nsec += (timeout_ms % 1000) * 1000000L;
            if (ts.tv_nsec >= 1000000000L) {
                ts.tv_sec  += 1;
                ts.tv_nsec -= 1000000000L;
            }
            int rc = pthread_cond_timedwait(&q->cond_not_empty, &q->mutex, &ts);
            if (rc == ETIMEDOUT) {
                pthread_mutex_unlock(&q->mutex);
                return NULL;
            }
        } else {
            pthread_cond_wait(&q->cond_not_empty, &q->mutex);
        }
    }

    if (q->blocked || q->count == 0) {
        pthread_mutex_unlock(&q->mutex);
        return NULL;
    }

    /* 取头结点 */
    msg_node_t* node = q->head;
    q->head = node->next;
    if (!q->head) q->tail = NULL;
    q->count--;

    void* data = node->data;
    if (data_size) *data_size = node->data_size;
    if (msg_type)  *msg_type  = node->msg_type;

    free(node);

    pthread_cond_signal(&q->cond_not_full);
    pthread_mutex_unlock(&q->mutex);

    return data;
}

void* msg_queue_peek(msg_queue_t* q, size_t* data_size, int* msg_type) {
    if (!q) return NULL;

    pthread_mutex_lock(&q->mutex);
    if (q->count == 0) {
        pthread_mutex_unlock(&q->mutex);
        return NULL;
    }

    if (data_size) *data_size = q->head->data_size;
    if (msg_type)  *msg_type  = q->head->msg_type;

    void* data = q->head->data;
    pthread_mutex_unlock(&q->mutex);
    return data;
}

int msg_queue_count(const msg_queue_t* q) {
    if (!q) return 0;
    /* const cast is safe — only reading count */
    msg_queue_t* mq = (msg_queue_t*)q;
    pthread_mutex_lock(&mq->mutex);
    int count = mq->count;
    pthread_mutex_unlock(&mq->mutex);
    return count;
}

int msg_queue_is_empty(const msg_queue_t* q) {
    return msg_queue_count(q) == 0;
}

void msg_queue_clear(msg_queue_t* q) {
    if (!q) return;

    pthread_mutex_lock(&q->mutex);

    msg_node_t* node = q->head;
    while (node) {
        msg_node_t* next = node->next;
        free(node->data);
        free(node);
        node = next;
    }
    q->head = q->tail = NULL;
    q->count = 0;

    pthread_cond_broadcast(&q->cond_not_full);
    pthread_mutex_unlock(&q->mutex);
}

void msg_queue_block(msg_queue_t* q) {
    if (!q) return;
    pthread_mutex_lock(&q->mutex);
    q->blocked = 1;
    pthread_cond_broadcast(&q->cond_not_empty);
    pthread_cond_broadcast(&q->cond_not_full);
    pthread_mutex_unlock(&q->mutex);
}

void msg_queue_unblock(msg_queue_t* q) {
    if (!q) return;
    pthread_mutex_lock(&q->mutex);
    q->blocked = 0;
    pthread_mutex_unlock(&q->mutex);
}
