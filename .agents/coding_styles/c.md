# C (ESP-IDF)

- Implement the module in ESP-IDF using C-style object-oriented design, not C++.
- Represent each module as an object with an opaque handle: typedef struct xxx_t *xxx_handle_t.
- The header should expose only the handle, config, events, callbacks, and public APIs.
- Define struct xxx_t only in the .c file to store object state and resources.
- Use ESP-IDF-style APIs: xxx_create/delete/start/stop/read/write/set/get.
- Use xxx_handle_t handle as the first parameter of object methods.
- Prefer esp_err_t as the return type for public APIs.
- Use const xxx_config_t *config as create input and xxx_handle_t *ret_handle as output.
- Resources must be allocated in create and fully released in delete.
- Internal resources may include memory, GPIO, I2C, SPI, timers, tasks, queues, and mutexes.
- Protect shared state with mutexes or semaphores when accessed by multiple tasks.
- Register callbacks with xxx_register_cb(), using handle, event, and user_ctx.
- For polymorphism, use an xxx_ops_t function pointer table and put base struct as the first member.

## Formatting

- Follow the [ESP-IDF style guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/contribute/style-guide.html). `astyle_py` with `.gitlab/ci/astyle-rules.yml` enforces indentation and braces; run `pre-commit run astyle_py --files <files>`.
- Always brace `if`/`else`/`for`/`while` bodies, including nested single statements that astyle leaves unbraced.
- Separate functions with one empty line; do not start or end a function body with an empty line.

## Public Header Layout

`components/foundation/claw_utils/include/claw_lifecycle.h` is the reference. Each header under `include/` uses this order, with one empty line between groups and between declarations:

1. SPDX notice, `#pragma once`, `<system>` includes, then `"project"` includes.
2. `#ifdef __cplusplus` / `extern "C" {` / `#endif`, closed at the end of the file.
3. Types, macros and functions, each with a Doxygen block:
   - `@brief` in one line; extra detail in the following lines indented under the brief text; `@note` for caller obligations such as thread or callback restrictions.
   - `@param[in]`, `@param[out]` or `@param[in,out]` for every parameter, with NULL handling when the function accepts it.
   - `@return` with one `- CODE  Meaning` line per code the implementation can actually return; read the `.c` file instead of guessing. Use `- Others  ...` for propagated errors. Omit `@return` for `void`.
   - Struct and enum members use trailing `/*!< ... */` comments; the module summary goes on the handle typedef.
- Comments are English, short, and describe the contract (ownership, lifetime, threading, units), not the implementation.
- Header comment rewrites must not change code tokens; only comments, whitespace and the `extern "C"` guard may differ.