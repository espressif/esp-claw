/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "display_presenter.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "claw_task.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define PRESENTER_TASK_NAME "display_present"
#define PRESENTER_TASK_STACK_BYTES 3072
/* Above the Lua job priority so a finished frame starts sending as soon as it is queued. */
#define PRESENTER_TASK_PRIORITY 6

struct display_presenter_t {
    display_service_session_handle_t session;
    SemaphoreHandle_t start; /* given by the owner to send blits[] or, with stop set, to exit */
    SemaphoreHandle_t done;  /* given by the task after each batch and on exit */
    display_service_raw_blit_t blits[DISPLAY_PRESENTER_MAX_BLITS];
    size_t count;
    esp_err_t result; /* written by the task before giving done */
    bool busy;        /* owner side: a batch was queued and done not yet taken */
    bool stop;
};

static void presenter_task(void *arg)
{
    display_presenter_handle_t presenter = arg;
    for (;;) {
        xSemaphoreTake(presenter->start, portMAX_DELAY);
        if (presenter->stop) {
            break;
        }
        esp_err_t err = ESP_OK;
        for (size_t i = 0; i < presenter->count && err == ESP_OK; ++i) {
            err = display_service_session_raw_blit(presenter->session, &presenter->blits[i]);
        }
        presenter->result = err;
        xSemaphoreGive(presenter->done);
    }
    /* The owner frees everything once done is given; touch nothing of the presenter after that. */
    xSemaphoreGive(presenter->done);
    claw_task_delete(NULL);
}

static void presenter_free(display_presenter_handle_t presenter)
{
    if (presenter->start != NULL) {
        vSemaphoreDelete(presenter->start);
    }
    if (presenter->done != NULL) {
        vSemaphoreDelete(presenter->done);
    }
    free(presenter);
}

esp_err_t display_presenter_create(display_service_session_handle_t session, display_presenter_handle_t *ret_presenter)
{
    if (session == NULL || ret_presenter == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_presenter = NULL;
    display_presenter_handle_t presenter = calloc(1, sizeof(*presenter));
    if (presenter == NULL) {
        return ESP_ERR_NO_MEM;
    }
    presenter->session = session;
    presenter->start = xSemaphoreCreateCounting(1, 0);
    presenter->done = xSemaphoreCreateCounting(1, 0);
    const claw_task_config_t task = {
        .name = PRESENTER_TASK_NAME, .stack_size = PRESENTER_TASK_STACK_BYTES, .priority = PRESENTER_TASK_PRIORITY,
        .core_id = tskNO_AFFINITY, .stack_policy = CLAW_TASK_STACK_INTERNAL_ONLY,
    };
    if (presenter->start == NULL || presenter->done == NULL ||
            claw_task_create(&task, presenter_task, presenter, NULL) != pdPASS) {
        presenter_free(presenter);
        return ESP_ERR_NO_MEM;
    }
    *ret_presenter = presenter;
    return ESP_OK;
}

/* Wait until queued blits are sent; returns the result of the last transfer. */
static esp_err_t display_presenter_wait(display_presenter_handle_t presenter)
{
    if (presenter == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!presenter->busy) {
        return ESP_OK;
    }
    xSemaphoreTake(presenter->done, portMAX_DELAY);
    presenter->busy = false;
    esp_err_t err = presenter->result;
    presenter->result = ESP_OK;
    return err;
}

esp_err_t display_presenter_submit(display_presenter_handle_t presenter, const display_service_raw_blit_t *blits, size_t count)
{
    if (presenter == NULL || blits == NULL || count == 0 || count > DISPLAY_PRESENTER_MAX_BLITS) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = display_presenter_wait(presenter);
    if (err != ESP_OK) {
        return err;
    }
    memcpy(presenter->blits, blits, count * sizeof(blits[0]));
    presenter->count = count;
    presenter->busy = true;
    xSemaphoreGive(presenter->start);
    return ESP_OK;
}

void display_presenter_delete(display_presenter_handle_t presenter)
{
    if (presenter == NULL) {
        return;
    }
    (void)display_presenter_wait(presenter);
    presenter->stop = true;
    xSemaphoreGive(presenter->start);
    xSemaphoreTake(presenter->done, portMAX_DELAY);
    presenter_free(presenter);
}
