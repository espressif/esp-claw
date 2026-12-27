/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Console Agent commands. Commands run on the console worker; the observer only copies into the mailbox.
#include "agent_host_console.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agent_host_mailbox.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_console.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define CLI_STREAM_CLOSE_MS 5000
#define CLI_TURN_WAIT_MS 130000
#define CLI_OPEN_RETRY_MS 10
#define SKILL_OUTPUT_BYTES (64 * 1024)

static const char *TAG = "agent_console";
static const claw_execution_context_t cli_context = {.source = CLAW_EXECUTION_CONSOLE, .principal = "console"};

struct agent_host_console_t {
    agent_host_handle_t agent;
    agent_host_mailbox_handle_t mailbox;
    uint32_t current_session, active_turn, pending_request;
    bool turn_pending, observing;
};
typedef enum {
    CLI_TURN_DONE,
    CLI_TURN_FAILED,
    CLI_TURN_INPUT_PENDING,
} cli_turn_result_t;

static bool observe(const agent_host_event_t *event, void *ctx)
{
    agent_host_console_handle_t c = ctx;
    return agent_host_mailbox_observe(c->mailbox, event, NULL);
}

static char *join_args(int argc, char **argv, int start)
{
    size_t length = 1;
    for (int i = start; i < argc; ++i) {
        length += strlen(argv[i]) + 1;
    }
    char *text = calloc(1, length);
    for (int i = start; text && i < argc; ++i) {
        if (i > start) {
            strcat(text, " ");
        }
        strcat(text, argv[i]);
    }
    return text;
}

static esp_err_t open_session(agent_host_console_handle_t c, uint32_t id)
{
    esp_err_t err = agent_host_mailbox_prepare_open(c->mailbox, id);
    if (err != ESP_OK) {
        return err;
    }
    int64_t deadline = esp_timer_get_time() + CLI_STREAM_CLOSE_MS * 1000LL;
    // CLOSED is observed just before the service retires its stream record.
    // Retry only a rejected open; an accepted open is never repeated.
    do {
        err = agent_host_session_open(c->agent, &cli_context, id);
        if (err != ESP_ERR_INVALID_STATE) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(CLI_OPEN_RETRY_MS) ? pdMS_TO_TICKS(CLI_OPEN_RETRY_MS) : 1);
    } while (esp_timer_get_time() < deadline);
    if (err != ESP_OK) {
        agent_host_mailbox_open_failed(c->mailbox, id);
    }
    return err;
}

static void delete_session(agent_host_console_handle_t c, uint32_t id)
{
    esp_err_t err = agent_host_session_delete(c->agent, &cli_context, id);
    if (err == ESP_OK) {
        agent_host_mailbox_forget(c->mailbox, id);
    } else {
        printf("Session cleanup failed; retained id=%" PRIu32 ": %s\n", id, esp_err_to_name(err));
    }
}

static esp_err_t create_session(agent_host_console_handle_t c, uint32_t *out_id)
{
    *out_id = 0;
    esp_err_t err =
        agent_host_session_create(c->agent, &cli_context, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, out_id);
    if (err != ESP_OK) {
        return err;
    }
    // Track before opening: the service may emit immediately on another task.
    err = agent_host_mailbox_track(c->mailbox, *out_id);
    if (err == ESP_OK) {
        err = open_session(c, *out_id);
    }
    if (err != ESP_OK) {
        delete_session(c, *out_id);
        *out_id = 0;
    }
    return err;
}

static esp_err_t close_session(agent_host_console_handle_t c, uint32_t id)
{
    if (!id || agent_host_mailbox_wait_closed(c->mailbox, id, 0) == ESP_OK) {
        return ESP_OK;
    }
    esp_err_t err = agent_host_session_close(c->agent, &cli_context, id);
    // A previous close may still be draining after its wait timed out.
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    return agent_host_mailbox_wait_closed(c->mailbox, id, CLI_STREAM_CLOSE_MS);
}

static void reset_turn(agent_host_console_handle_t c)
{
    c->active_turn = c->pending_request = 0;
    c->turn_pending = false;
}

static cli_turn_result_t receive_and_print(agent_host_console_handle_t c, uint32_t session_id, bool track_input)
{
    uint32_t target_turn_id = track_input ? c->active_turn : 0;
    bool saw_error = false;
    for (;;) {
        agent_host_mailbox_event_t event = {0};
        esp_err_t err = agent_host_mailbox_receive(c->mailbox, session_id, CLI_TURN_WAIT_MS, &event);
        if (err != ESP_OK) {
            printf("Console result unavailable (%s); requesting cancellation; effects may have occurred\n",
                   esp_err_to_name(err));
            (void)agent_host_session_cancel(c->agent, &cli_context, session_id);
            return CLI_TURN_FAILED;
        }
        if (event.kind == CLAW_AGENT_EVENT_KIND_TURN_STARTED && event.origin == CLAW_AGENT_TURN_ORIGIN_USER &&
                !target_turn_id) {
            target_turn_id = event.turn_id;
            if (track_input) {
                c->active_turn = target_turn_id;
            }
        }
        bool current = target_turn_id && event.turn_id == target_turn_id;
        cli_turn_result_t result = CLI_TURN_DONE;
        bool finished = false;
        switch (event.kind) {
        case CLAW_AGENT_EVENT_KIND_OUTPUT_END:
            printf("\nassistant [session=%" PRIu32 " turn=%" PRIu32 "%s]> %s\n", session_id, event.turn_id,
                   current ? "" : " background", event.text ? event.text : "");
            break;
        case CLAW_AGENT_EVENT_KIND_TOOL_RESULT:
            printf("[tool turn=%" PRIu32 "] %s\n", event.turn_id, event.text ? event.text : "unknown");
            break;
        case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
            printf("input requested id=%" PRIu32 " turn=%" PRIu32 ": %s\n", event.request_id, event.turn_id,
                   event.text ? event.text : "");
            if (current) {
                if (track_input) {
                    c->pending_request = event.request_id;
                    printf("Use: respond <answer>\n");
                }
                result = CLI_TURN_INPUT_PENDING;
                finished = true;
            }
            break;
        case CLAW_AGENT_EVENT_KIND_ERROR:
            printf("error [turn=%" PRIu32 "]> %s\n", event.turn_id, event.text ? event.text : "unknown");
            saw_error |= current;
            break;
        case CLAW_AGENT_EVENT_KIND_TURN_ENDED:
            if (current) {
                if (track_input) {
                    reset_turn(c);
                }
                result = saw_error ? CLI_TURN_FAILED : CLI_TURN_DONE;
                finished = true;
            }
            break;
        case CLAW_AGENT_EVENT_KIND_CLOSED:
            if (track_input && c->current_session == session_id) {
                c->current_session = 0;
                reset_turn(c);
            }
            printf("session closed\n");
            result = CLI_TURN_FAILED;
            finished = true;
            break;
        default:
            break;
        }
        agent_host_mailbox_event_free(&event);
        if (finished) {
            return result;
        }
    }
}

static cli_turn_result_t submit_and_print(agent_host_console_handle_t c, const char *prompt, uint32_t session_id,
                                          bool track_input)
{
    printf("Submitting [session=%" PRIu32 "]...\n", session_id);
    esp_err_t err = agent_host_session_submit(c->agent, &cli_context, session_id, prompt);
    if (err != ESP_OK) {
        printf("submit failed: %s\n", esp_err_to_name(err));
        return CLI_TURN_FAILED;
    }
    if (track_input) {
        c->turn_pending = true;
    }
    return receive_and_print(c, session_id, track_input);
}

static int cmd_ask(void *ctx, int argc, char **argv)
{
    agent_host_console_handle_t c = ctx;
    if (argc < 2) {
        printf("Usage: ask <prompt>\n");
        return 1;
    }
    if (c->turn_pending || c->pending_request) {
        printf("A turn is pending; use respond, or switch sessions to close it\n");
        return 1;
    }
    char *prompt = join_args(argc, argv, 1);
    if (!prompt) {
        printf("Out of memory\n");
        return 1;
    }
    esp_err_t err = ESP_OK;
    if (!c->current_session) {
        err = create_session(c, &c->current_session);
        if (err == ESP_OK) {
            printf("Created ephemeral session %" PRIu32 "\n", c->current_session);
        }
    }
    int rc = 1;
    if (err != ESP_OK) {
        printf("session create failed: %s\n", esp_err_to_name(err));
    } else {
        rc = submit_and_print(c, prompt, c->current_session, true) == CLI_TURN_FAILED;
    }
    free(prompt);
    return rc;
}

static int cmd_ask_once(void *ctx, int argc, char **argv)
{
    agent_host_console_handle_t c = ctx;
    if (argc < 2) {
        printf("Usage: ask_once <prompt>\n");
        return 1;
    }
    char *prompt = join_args(argc, argv, 1);
    if (!prompt) {
        printf("Out of memory\n");
        return 1;
    }
    uint32_t session_id = 0;
    esp_err_t err = create_session(c, &session_id);
    if (err != ESP_OK) {
        printf("session create failed: %s\n", esp_err_to_name(err));
        free(prompt);
        return 1;
    }
    cli_turn_result_t turn = submit_and_print(c, prompt, session_id, false);
    free(prompt);
    if (turn == CLI_TURN_INPUT_PENDING) {
        printf("ask_once cannot leave an input request pending; cancelling turn\n");
        (void)agent_host_session_cancel(c->agent, &cli_context, session_id);
    }
    int rc = turn == CLI_TURN_DONE ? 0 : 1;
    err = close_session(c, session_id);
    if (err != ESP_OK) {
        printf("session close failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    err = agent_host_session_delete(c->agent, &cli_context, session_id);
    if (err != ESP_OK) {
        printf("session delete failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    agent_host_mailbox_forget(c->mailbox, session_id);
    return rc;
}

static bool parse_session_id(const char *value, uint32_t *out_id)
{
    char *end = NULL;
    unsigned long parsed = strtoul(value, &end, 10);
    if (!value[0] || *end || parsed == 0 || parsed > UINT32_MAX) {
        return false;
    }
    *out_id = (uint32_t)parsed;
    return true;
}

static int cmd_session(void *ctx, int argc, char **argv)
{
    agent_host_console_handle_t c = ctx;
    uint32_t previous = c->current_session, next = 0;
    if (argc == 1) {
        if (!previous) {
            printf("Current session: none (next ask creates an ephemeral session)\n");
        } else {
            printf("Current session: %" PRIu32 " (ephemeral)\n", previous);
        }
        return 0;
    }
    if (argc != 2) {
        printf("Usage: session [new|id]\n");
        return 1;
    }
    bool created = false;
    esp_err_t err;
    if (!strcmp(argv[1], "new")) {
        err = create_session(c, &next);
        created = err == ESP_OK;
    } else if (parse_session_id(argv[1], &next)) {
        if (next == previous) {
            printf("Current session: %" PRIu32 "\n", previous);
            return 0;
        }
        if (!agent_host_mailbox_owns(c->mailbox, next)) {
            printf("session %" PRIu32 " is not a CLI-created ephemeral session\n", next);
            return 1;
        }
        err = open_session(c, next);
    } else {
        printf("session id must be a non-zero integer or 'new'\n");
        return 1;
    }
    if (err != ESP_OK) {
        printf("session open failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    err = close_session(c, previous);
    if (err != ESP_OK) {
        printf("current session close failed: %s\n", esp_err_to_name(err));
        esp_err_t closed = close_session(c, next);
        if (created && closed == ESP_OK) {
            delete_session(c, next);
        }
        if (closed != ESP_OK) {
            printf("Retained closing session %" PRIu32 "\n", next);
        }
        return 1;
    }
    c->current_session = next;
    reset_turn(c);
    printf("Switched to session: %" PRIu32 "\n", next);
    return 0;
}

static int cmd_respond(void *ctx, int argc, char **argv)
{
    agent_host_console_handle_t c = ctx;
    if (argc < 2) {
        printf("Usage: respond <answer>\n");
        return 1;
    }
    if (!c->current_session || !c->pending_request) {
        printf("No pending input request\n");
        return 1;
    }
    char *response = join_args(argc, argv, 1);
    if (!response) {
        printf("Out of memory\n");
        return 1;
    }
    esp_err_t err = agent_host_session_respond(c->agent, &cli_context, c->current_session, c->pending_request, response);
    free(response);
    if (err != ESP_OK) {
        printf("respond failed: %s\n", esp_err_to_name(err));
        return 1;
    }
    c->pending_request = 0;
    return receive_and_print(c, c->current_session, true) == CLI_TURN_FAILED;
}

static int cmd_skill(void *ctx, int argc, char **argv)
{
    (void)ctx;
    static const char *usage = "Usage: skill <list|catalog|load|reload> [skill_id]";
    if (argc < 2) {
        puts(usage);
        return 1;
    }
    if (!strcmp(argv[1], "reload")) {
        esp_err_t err = claw_agent_skills_reload();
        printf("%s\n", err == ESP_OK ? "Skills reloaded" : esp_err_to_name(err));
        return err == ESP_OK ? 0 : 1;
    }
    bool list = !strcmp(argv[1], "list"), catalog = !strcmp(argv[1], "catalog"), load = !strcmp(argv[1], "load");
    if (!list && !catalog && !load) {
        puts(usage);
        return 1;
    }
    if (load && argc < 3) {
        printf("Usage: skill load <skill_id>\n");
        return 1;
    }
    char *output = calloc(1, SKILL_OUTPUT_BYTES);
    if (!output) {
        printf("Out of memory\n");
        return 1;
    }
    esp_err_t err = list      ? claw_agent_skills_list(output, SKILL_OUTPUT_BYTES)
                    : catalog ? claw_agent_skills_catalog(output, SKILL_OUTPUT_BYTES)
                    : claw_agent_skill_document(argv[2], output, SKILL_OUTPUT_BYTES);
    if (err == ESP_OK) {
        printf("%s\n", output);
    } else {
        printf("skill %s failed: %s\n", argv[1], esp_err_to_name(err));
    }
    free(output);
    return err == ESP_OK ? 0 : 1;
}

esp_err_t agent_host_console_create(agent_host_handle_t agent, agent_host_console_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(agent && ret_handle, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    *ret_handle = NULL;
    agent_host_console_handle_t c = calloc(1, sizeof(*c));
    ESP_RETURN_ON_FALSE(c, ESP_ERR_NO_MEM, TAG, "no memory for console");
    c->agent = agent;
    esp_err_t err = agent_host_mailbox_create(&c->mailbox);
    if (err == ESP_OK) {
        err = agent_host_add_observer(agent, observe, c);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Create failed: %s", esp_err_to_name(err));
        agent_host_mailbox_delete(c->mailbox);
        free(c);
        return err;
    }
    c->observing = true;
    *ret_handle = c;
    return ESP_OK;
}

esp_err_t agent_host_console_register_skill_command(void)
{
    const esp_console_cmd_t cmd = {
        .command = "skill",
        .help = "Skill operations: skill <list|catalog|load|reload> [skill_id]",
        .func_w_context = cmd_skill,
        .context = NULL,
    };
    return esp_console_cmd_register(&cmd);
}

esp_err_t agent_host_console_register_commands(agent_host_console_handle_t c)
{
    ESP_RETURN_ON_FALSE(c, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    static const struct {
        const char *command, *help;
        int (*func)(void *, int, char **);
    } commands[] = {
        {"ask", "Submit a multi-turn prompt using the current session: ask <prompt>", cmd_ask},
        {"ask_once", "Submit a single-turn prompt without session history: ask_once <prompt>", cmd_ask_once},
        {"session", "Show, create, or switch numeric sessions: session [new|id]", cmd_session},
        {"respond", "Respond to the current agent input request: respond <answer>", cmd_respond},
    };
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        const esp_console_cmd_t cmd = {
            .command = commands[i].command, .help = commands[i].help, .func_w_context = commands[i].func, .context = c
        };
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&cmd), TAG, "Register %s", cmd.command);
    }
    return agent_host_console_register_skill_command();
}

esp_err_t agent_host_console_delete(agent_host_console_handle_t c)
{
    if (!c) {
        return ESP_OK;
    }
    if (c->observing) {
        ESP_RETURN_ON_ERROR(agent_host_remove_observer(c->agent, observe, c), TAG, "Stop observing");
        c->observing = false;
    }
    agent_host_mailbox_delete(c->mailbox);
    free(c);
    return ESP_OK;
}
