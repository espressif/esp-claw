/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// POSIX blocking queue/semaphore adapter for the production thread.sync module.
#include "freertos/semphr.h"
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct host_queue_t {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    unsigned depth, count, head;
    size_t item_size;
    unsigned char *data;
};

QueueHandle_t xQueueCreate(unsigned depth, size_t size)
{
    QueueHandle_t queue = calloc(1, sizeof(*queue));
    if (!queue) {
        return NULL;
    }
    queue->data = calloc(depth, size ? size : 1);
    if (!queue->data) {
        free(queue);
        return NULL;
    }
    assert(!pthread_mutex_init(&queue->mutex, NULL));
    assert(!pthread_cond_init(&queue->changed, NULL));
    queue->depth = depth; queue->item_size = size;
    return queue;
}

void vQueueDelete(QueueHandle_t queue)
{
    assert(!pthread_cond_destroy(&queue->changed));
    assert(!pthread_mutex_destroy(&queue->mutex));
    free(queue->data); free(queue);
}

static BaseType_t transfer(QueueHandle_t queue, void *data, TickType_t wait, bool send)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += wait / 1000;
    deadline.tv_nsec += (long)(wait % 1000) * 1000000;
    if (deadline.tv_nsec >= 1000000000) {
        ++deadline.tv_sec;
        deadline.tv_nsec -= 1000000000;
    }
    pthread_mutex_lock(&queue->mutex);
    while (send ? queue->count == queue->depth : !queue->count) {
        if (!wait) {
            pthread_mutex_unlock(&queue->mutex);
            return pdFALSE;
        }
        int err = wait == portMAX_DELAY ? pthread_cond_wait(&queue->changed, &queue->mutex) :
                  pthread_cond_timedwait(&queue->changed, &queue->mutex, &deadline);
        if (err == ETIMEDOUT) {
            pthread_mutex_unlock(&queue->mutex);
            return pdFALSE;
        }
        assert(!err);
    }
    if (send) {
        if (queue->item_size) {
            memcpy(queue->data + ((queue->head + queue->count) % queue->depth) * queue->item_size, data, queue->item_size);
        }
        ++queue->count;
    } else {
        if (queue->item_size) {
            memcpy(data, queue->data + queue->head * queue->item_size, queue->item_size);
        }
        queue->head = (queue->head + 1) % queue->depth;
        --queue->count;
    }
    pthread_cond_broadcast(&queue->changed);
    pthread_mutex_unlock(&queue->mutex);
    return pdTRUE;
}

BaseType_t xQueueSend(QueueHandle_t queue, const void *data, TickType_t wait)
{
    return transfer(queue, (void *)data, wait, true);
}

BaseType_t xQueueReceive(QueueHandle_t queue, void *data, TickType_t wait)
{
    return transfer(queue, data, wait, false);
}

unsigned uxQueueMessagesWaiting(QueueHandle_t queue)
{
    pthread_mutex_lock(&queue->mutex); unsigned count = queue->count; pthread_mutex_unlock(&queue->mutex);
    return count;
}

SemaphoreHandle_t xSemaphoreCreateCounting(unsigned maximum, unsigned initial)
{
    QueueHandle_t queue = xQueueCreate(maximum, 0);
    if (queue) {
        queue->count = initial;
    }
    return queue;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void)
{
    return xSemaphoreCreateCounting(1, 1);
}
