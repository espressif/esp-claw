#!/usr/bin/env python3
"""Generate a lifecycle-owned mDNS state patch for the pinned Mosaico build.

The SDK remains untouched. Exact anchors intentionally fail on upstream drift.
All protocol state belongs to the responder allocation; only its root pointer
remains in external BSS. FreeRTOS allocates its own internal TCB dynamically.
"""
from pathlib import Path
import argparse
import re


def replace(source, before, after, count=1):
    if source.count(before) != count:
        raise ValueError(f'mDNS source drift: expected {count} instances of {before!r}')
    return source.replace(before, after)


def state(source, name, declarations, fields, initialize=''):
    anchor = declarations[0]
    for declaration in declarations[1:]:
        source = replace(source, declaration, '')
    typedef = f'mosaico_mdns_{name}_state_t'
    generated = 'typedef struct {\n' + fields + f'\n}} {typedef};\n'
    generated += f'void *mosaico_mdns_{name}_create(void)\n{{\n'
    generated += f'    {typedef} *state = heap_caps_calloc(1, sizeof(*state), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);\n'
    generated += initialize + '    return state;\n}\n'
    generated += f'static inline {typedef} *mosaico_mdns_{name}_state(void)\n{{\n'
    generated += f'    return mosaico_mdns_state_get(MOSAICO_MDNS_{name.upper()});\n}}\n'
    for field in re.findall(r'\bv_(\w+)', fields):
        generated += f'#define {field} (mosaico_mdns_{name}_state()->v_{field})\n'
    return replace(source, anchor, generated)


def generate(original, output):
    names = ['service', 'pcb', 'netif', 'networking_lwip', 'send', 'utils', 'receive', 'querier', 'browser']
    output.mkdir(parents=True, exist_ok=True)
    header = '#pragma once\n#include "esp_err.h"\n#include <stddef.h>\ntypedef enum {\n'
    header += ''.join(f'    MOSAICO_MDNS_{name.upper()},\n' for name in names)
    header += '    MOSAICO_MDNS_STATE_COUNT\n} mosaico_mdns_state_id_t;\n'
    header += 'void *mosaico_mdns_state_get(mosaico_mdns_state_id_t id);\n'
    header += ''.join(f'void *mosaico_mdns_{name}_create(void);\n' for name in names)
    (output / 'mosaico_mdns_state.h').write_text(header)
    sources = {name: (original / f'mdns_{name}.c').read_text() for name in names + ['responder']}

    sources['pcb'] = state(sources['pcb'], 'pcb',
        ['static mdns_pcb_t s_pcbs[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX];'],
        '    mdns_pcb_t v_s_pcbs[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX];')
    sources['networking_lwip'] = state(sources['networking_lwip'], 'networking_lwip',
        ['static interfaces_t s_interfaces[MDNS_MAX_INTERFACES];', 'static struct udp_pcb *s_pcb_main = NULL;'],
        '    interfaces_t v_s_interfaces[MDNS_MAX_INTERFACES];\n    struct udp_pcb *v_s_pcb_main;')
    netif = sources['netif']
    match = re.search(r'static mdns_interfaces_t s_esp_netifs\[MDNS_MAX_INTERFACES\] = \{.*?\n};', netif, re.S)
    if not match:
        raise ValueError('mDNS source drift: interface defaults missing')
    defaults = match[0].replace('static mdns_interfaces_t s_esp_netifs', 'static const mdns_interfaces_t mosaico_netif_defaults')
    sources['netif'] = state(netif, 'netif', [match[0]],
        '    mdns_interfaces_t v_s_esp_netifs[MDNS_MAX_INTERFACES];',
        defaults + '\n    if (state) memcpy(state->v_s_esp_netifs, mosaico_netif_defaults, sizeof(state->v_s_esp_netifs));\n')
    for name, declaration, field_type, field_name in [
        ('querier', 'static mdns_search_once_t *s_search_once;', 'mdns_search_once_t *', 's_search_once'),
        ('browser', 'static mdns_browse_t *s_browse;', 'mdns_browse_t *', 's_browse'),
    ]:
        sources[name] = state(sources[name], name, [declaration], f'    {field_type}v_{field_name};')

    send = sources['send']
    for before, after in [
        ('    static uint8_t share_step = 0;', '    uint8_t *share_step = &mosaico_mdns_send_state()->share_step;'),
        ('    static char buf[MDNS_NAME_BUF_LEN];', '    char *buf = mosaico_mdns_send_state()->name;'),
        ('    static uint8_t packet[MDNS_MAX_PACKET_SIZE];', '    uint8_t *packet = mosaico_mdns_send_state()->packet;'),
        ('                static uint8_t pkt[MDNS_MAX_PACKET_SIZE];', '                uint8_t *pkt = mosaico_mdns_send_state()->subtype_packet;'),
    ]:
        send = replace(send, before, after)
    # Keep the round-robin counter in its state object, without a global macro.
    send = replace(send, '(share_step * 25)', '(*share_step * 25)')
    send = replace(send, 'share_step = (share_step + 1)', '*share_step = (*share_step + 1)')
    sources['send'] = state(send, 'send', ['static mdns_tx_packet_t *s_tx_queue_head;'],
        '    mdns_tx_packet_t *v_s_tx_queue_head;\n    uint8_t share_step;\n'
        '    char name[MDNS_NAME_BUF_LEN];\n    uint8_t packet[MDNS_MAX_PACKET_SIZE];\n'
        '    uint8_t subtype_packet[MDNS_MAX_PACKET_SIZE];')
    utils = replace(sources['utils'], '    static char buf[MDNS_NAME_BUF_LEN];',
                    '    char *buf = mosaico_mdns_utils_state()->name;')
    sources['utils'] = state(utils, 'utils', ['static const char *TAG = "mdns_utils";'],
        '    char name[MDNS_NAME_BUF_LEN];') + '\n'
    sources['utils'] = sources['utils'].replace('typedef struct {', 'static const char *TAG = "mdns_utils";\ntypedef struct {', 1)
    receive = replace(sources['receive'], '    static mdns_name_t n;',
                      '    mdns_name_t *name_scratch = &mosaico_mdns_receive_state()->name;')
    receive = replace(receive, '    mdns_name_t *name = &n;', '    mdns_name_t *name = name_scratch;')
    sources['receive'] = state(receive, 'receive', ['static const char *TAG = "mdns_receive";'], '    mdns_name_t name;')
    sources['receive'] = sources['receive'].replace('typedef struct {', 'static const char *TAG = "mdns_receive";\ntypedef struct {', 1)

    service = sources['service']
    service = replace(service, '#if !MDNS_TASK_USE_SIMPLE_CREATE\nstatic StackType_t *s_stack_buffer;\n#endif', '')
    service = state(service, 'service', [
        'static volatile TaskHandle_t s_service_task_handle = NULL;',
        'static SemaphoreHandle_t s_service_semaphore = NULL;',
        'static QueueHandle_t s_action_queue;', 'static esp_timer_handle_t s_timer_handle;'],
        '    volatile TaskHandle_t v_s_service_task_handle;\n    SemaphoreHandle_t v_s_service_semaphore;\n'
        '    QueueHandle_t v_s_action_queue;\n    esp_timer_handle_t v_s_timer_handle;')
    begin = service.index('static esp_err_t create_task_with_caps(void)\n{')
    end = service.index('\n/**', begin)
    service = service[:begin] + '''static esp_err_t create_task_with_caps(void)
{
    BaseType_t result = xTaskCreatePinnedToCoreWithCaps(service_task, "mdns", MDNS_SERVICE_STACK_DEPTH,
        NULL, MDNS_TASK_PRIORITY, (TaskHandle_t *)&s_service_task_handle, MDNS_TASK_AFFINITY,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return result == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
''' + service[end:]
    service = replace(service, '        vTaskDelete(task_handle);', '        vTaskDeleteWithCaps(task_handle);')
    service = replace(service, '#if !MDNS_TASK_USE_SIMPLE_CREATE\n    mdns_mem_task_free(s_stack_buffer);\n#endif', '')
    sources['service'] = service

    responder = sources['responder']
    responder = replace(responder, '    SemaphoreHandle_t action_sema;\n} mdns_server_t;',
        '    SemaphoreHandle_t action_sema;\n    void *state[MOSAICO_MDNS_STATE_COUNT];\n} mdns_server_t;')
    responder = replace(responder, 'static mdns_server_t *s_server = NULL;',
        'static EXT_RAM_BSS_ATTR mdns_server_t *s_server;\n'
        'void *mosaico_mdns_state_get(mosaico_mdns_state_id_t id) { return s_server->state[id]; }')
    anchor = '    return ESP_OK;\n}\n\nstatic void free_delegated_hostnames'
    factories = ',\n'.join(f'        mosaico_mdns_{name}_create' for name in names[:-1])
    factories += ',\n#ifdef CONFIG_MDNS_ENABLE_BROWSE\n        mosaico_mdns_browser_create\n#else\n        NULL\n#endif'
    responder = replace(responder, anchor, f'''    static void *(*const create_state[MOSAICO_MDNS_STATE_COUNT])(void) = {{
{factories}
    }};
    for (size_t i = 0; i < MOSAICO_MDNS_STATE_COUNT; ++i) {{
        if (!create_state[i]) continue;
        s_server->state[i] = create_state[i]();
        if (!s_server->state[i]) {{
            mdns_priv_responder_free();
            return ESP_ERR_NO_MEM;
        }}
    }}
    return ESP_OK;
}}

static void free_delegated_hostnames''')
    responder = replace(responder, '    mdns_mem_free(s_server);\n    s_server = NULL;',
        '    for (size_t i = 0; i < MOSAICO_MDNS_STATE_COUNT; ++i) free(s_server->state[i]);\n'
        '    mdns_mem_free(s_server);\n    s_server = NULL;')
    # The original failed semaphore allocation leaves a dangling root.
    responder = replace(responder, '        mdns_mem_free(s_server);\n        return ESP_ERR_NO_MEM;',
        '        mdns_mem_free(s_server);\n        s_server = NULL;\n        return ESP_ERR_NO_MEM;')
    responder = replace(responder, 'void mdns_priv_responder_free(void)\n{',
        'void mdns_priv_responder_free(void)\n{\n    if (!s_server) return;')
    sources['responder'] = responder
    for name, source in sources.items():
        prefix = '#include "esp_attr.h"\n#include "esp_heap_caps.h"\n#include "mosaico_mdns_state.h"\n'
        if name == 'responder':
            prefix += '#include "mdns_responder.h"\n'
        (output / f'mdns_{name}.c').write_text(prefix + source)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('original', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    generate(args.original, args.output)
