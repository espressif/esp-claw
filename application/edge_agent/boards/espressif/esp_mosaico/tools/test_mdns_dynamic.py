#!/usr/bin/env python3
"""Exercise the generated production init/free code under every allocation failure."""
from pathlib import Path
import os
import subprocess
import tempfile
from patch_mdns import generate


def function(source, name):
    start = source.index(name + '(void)\n{')
    start = source.rfind('\n', 0, start) + 1
    return source[start:source.index('\n}', start) + 2]


def main():
    board = Path(__file__).resolve().parents[1]
    component = board.parents[2] / 'managed_components/espressif__mdns'
    with tempfile.TemporaryDirectory(prefix='mosaico-mdns-') as directory:
        output = Path(directory)
        generate(component, output)
        responder = (output / 'mdns_responder.c').read_text()
        (output / 'esp_err.h').write_text('#define ESP_OK 0\n#define ESP_ERR_NO_MEM -1\ntypedef int esp_err_t;\n')
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "mosaico_mdns_state.h"
static unsigned allocation, fail_at, live;
static void *allocate(size_t size) {
    if (++allocation == fail_at) return NULL;
    void *p = malloc(size); assert(p); ++live; return p;
}
static void release(void *p) { if (p) { assert(live); --live; free(p); } }
#define free release
#define HOOK_MALLOC_FAILED ((void)0)
#define CONFIG_MDNS_ENABLE_BROWSE 1
#define mdns_mem_malloc allocate
#define mdns_mem_free release
#define xSemaphoreCreateBinary() allocate(16)
#define vSemaphoreDelete release
typedef void *mdns_hostname_changed_callback_t;
typedef void *mdns_srv_item_t;
typedef void *mdns_host_item_t;
typedef void *SemaphoreHandle_t;
static void free_delegated_hostnames(void) {}
static void free_hostname_changed_callbacks(void) {}
void mdns_priv_responder_free(void);
'''
        start = responder.index('typedef struct mdns_server_s')
        code += responder[start:responder.index('} mdns_server_t;', start) + len('} mdns_server_t;')]
        code += '\nstatic mdns_server_t *s_server;\n'
        header = (output / 'mosaico_mdns_state.h').read_text()
        import re
        for name in re.findall(r'void \*(mosaico_mdns_\w+_create)\(void\);', header):
            code += f'void *{name}(void) {{ return allocate(32); }}\n'
        code += function(responder, 'mdns_priv_responder_init') + '\n'
        code += function(responder, 'mdns_priv_responder_free') + '\n'
        code += r'''
int main(void) {
    // Root, semaphore and each protocol-state allocation must unwind completely.
    for (fail_at = 1; fail_at <= 2 + MOSAICO_MDNS_STATE_COUNT; ++fail_at) {
        allocation = 0;
        assert(mdns_priv_responder_init() == ESP_ERR_NO_MEM);
        assert(!s_server && !live);
        mdns_priv_responder_free();
    }
    fail_at = 0;
    for (unsigned i = 0; i < 100; ++i) {
        assert(mdns_priv_responder_init() == ESP_OK);
        assert(live == 2 + MOSAICO_MDNS_STATE_COUNT);
        mdns_priv_responder_free();
        assert(!s_server && !live);
    }
    puts("mDNS generated lifecycle: all 11 allocation failures and 100 restarts passed");
}
'''
        source = output / 'lifecycle.c'
        source.write_text(code)
        binary = output / 'lifecycle'
        subprocess.run([os.environ.get('CC', 'cc'), '-std=c11', '-g', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-I' + str(output),
                        str(source), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
