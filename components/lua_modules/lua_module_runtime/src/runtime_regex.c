/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "runtime_regex.h"
#include <ctype.h>
#include <sys/types.h> /* newlib <regex.h> uses off_t for regoff_t without defining it */
#include <regex.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "claw_lua_module.h"
#include "lauxlib.h"

#define REGEX_METATABLE "runtime.regex"
#define REGEX_PATTERN_MAX 512
#define REGEX_LIVE_MAX 16
#define REGEX_COST_MAX 8192         /* translated bytes weighted by the largest nested repeat */
#define REGEX_EXPANSION_MAX 9       /* output bytes per input byte; `\b` -> REGEX_WORD_BOUNDARY is the widest */
#define REGEX_DEPTH_MAX 16
#define REGEX_REPEAT_MAX 255
#define REGEX_REPEAT_BUDGET 256     /* bounded repeats are expanded by copying, so nested counts multiply */
#define REGEX_CAPTURES_MAX 9
#define REGEX_SLOTS_MAX 32          /* regexec match slots, including groups the translation adds */
#define REGEX_ERROR_MAX 128
#define REGEX_ERE_SPECIAL ".[]()*+?{}|^$\\"
#define REGEX_SWAPPED_OPERATORS "()|{}+?"   /* operators escaped in BRE and bare in ERE */

/* glibc spells word boundaries as GNU escapes, the BSD-derived newlib and picolibc as bracket classes;
 * those have no either-side boundary, so `\b` becomes a group of both. */
#if defined(__GLIBC__)
#define REGEX_WORD_START "\\<"
#define REGEX_WORD_END "\\>"
#define REGEX_WORD_BOUNDARY "\\b"
#define REGEX_WORD_BOUNDARY_GROUPS 0
#else
#define REGEX_WORD_START "[[:<:]]"
#define REGEX_WORD_END "[[:>:]]"
#define REGEX_WORD_BOUNDARY "([[:<:]]|[[:>:]])"
#define REGEX_WORD_BOUNDARY_GROUPS 1
#endif

typedef struct {
    size_t count;
    size_t cost;
} regex_usage_t;

typedef struct {
    regex_t compiled;
    regex_usage_t *usage;   /*!< Owned by the protected metatable for this VM */
    size_t cost;
    size_t groups;                              /*!< Groups written in the pattern */
    uint8_t capture_slot[REGEX_CAPTURES_MAX];   /*!< regexec slot of each of the first captures */
    bool empty;     /*!< Empty pattern: matches the empty string at the start position without regexec */
} regex_object_t;

typedef enum {
    TOKEN_LITERAL,
    TOKEN_ESCAPE,
    TOKEN_GROUP_OPEN,
    TOKEN_GROUP_CLOSE,
    TOKEN_ALTERNATION,
    TOKEN_STAR,
    TOKEN_PLUS,
    TOKEN_QUESTION,
    TOKEN_INTERVAL,
    TOKEN_BRACKET,
    TOKEN_ANY,
    TOKEN_CARET,
    TOKEN_DOLLAR,
} regex_token_t;

/* Translates POSIX BRE or ERE with common GNU and Perl escapes into the plain ERE regcomp accepts. */
typedef struct {
    const char *pattern;
    size_t length;
    size_t pos;
    bool basic;
    char *out;
    size_t used;
    size_t capacity;
    uint32_t inner[REGEX_DEPTH_MAX + 1];    /*!< Largest repeat product inside each open group */
    size_t depth;
    uint32_t last;                          /*!< Repeat product of the last atom; 0 when nothing can repeat */
    size_t slots;                           /*!< Groups emitted, including those the translation adds */
    size_t groups;                          /*!< Groups written in the pattern */
    uint8_t capture_slot[REGEX_CAPTURES_MAX];
    char error[REGEX_ERROR_MAX];
} regex_translator_t;

static bool fail(regex_translator_t *t, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(t->error, sizeof(t->error), format, args);
    va_end(args);
    return false;
}

static bool emit_bytes(regex_translator_t *t, const char *text, size_t length)
{
    if (t->used + length >= t->capacity) {
        return fail(t, "pattern is too long");
    }
    memcpy(t->out + t->used, text, length);
    t->used += length;
    return true;
}

static bool emit(regex_translator_t *t, const char *text)
{
    return emit_bytes(t, text, strlen(text));
}

static bool emit_literal(regex_translator_t *t, char c)
{
    char text[2] = {'\\', c};
    return strchr(REGEX_ERE_SPECIAL, c) ? emit_bytes(t, text, 2) : emit_bytes(t, &c, 1);
}

static char peek(const regex_translator_t *t, size_t offset)
{
    return t->pos + offset < t->length ? t->pattern[t->pos + offset] : '\0';
}

static regex_token_t operator_token(char c)
{
    switch (c) {
    case '(':
        return TOKEN_GROUP_OPEN;
    case ')':
        return TOKEN_GROUP_CLOSE;
    case '|':
        return TOKEN_ALTERNATION;
    case '{':
        return TOKEN_INTERVAL;
    case '+':
        return TOKEN_PLUS;
    case '?':
        return TOKEN_QUESTION;
    default:
        return TOKEN_LITERAL;
    }
}

static regex_token_t next_token(regex_translator_t *t, char *c)
{
    char ch = t->pattern[t->pos++];
    if (ch == '\\') {
        *c = t->pos < t->length ? t->pattern[t->pos++] : '\0';
        if (*c != '\0' && strchr(REGEX_SWAPPED_OPERATORS, *c)) {
            return t->basic ? operator_token(*c) : TOKEN_LITERAL;
        }
        return TOKEN_ESCAPE;
    }
    *c = ch;
    if (strchr(REGEX_SWAPPED_OPERATORS, ch)) {
        return t->basic ? TOKEN_LITERAL : operator_token(ch);
    }
    switch (ch) {
    case '*':
        return TOKEN_STAR;
    case '[':
        return TOKEN_BRACKET;
    case '.':
        return TOKEN_ANY;
    case '^':
        return TOKEN_CARET;
    case '$':
        return TOKEN_DOLLAR;
    default:
        return TOKEN_LITERAL;
    }
}

/* True when the next token closes a group, starts another alternative or ends the pattern. */
static bool at_branch_end(const regex_translator_t *t)
{
    char c = peek(t, 0);
    if (c == '\0') {
        return true;
    }
    if (t->basic) {
        return c == '\\' && (peek(t, 1) == ')' || peek(t, 1) == '|');
    }
    return c == ')' || c == '|';
}

static bool reject_lazy(regex_translator_t *t)
{
    char c = peek(t, 0);
    if (t->basic) {
        c = c == '\\' ? peek(t, 1) : '\0';
    }
    if (c == '?' || c == '+') {
        return fail(t, "lazy or possessive quantifiers such as *? are Perl syntax; POSIX quantifiers are greedy, "
                    "so match up to a delimiter with a set such as [^,]*");
    }
    return true;
}

static bool translate_escape(regex_translator_t *t, char c)
{
    static const struct {
        char escape;
        const char *ere;
    } classes[] = {
        {'d', "[0-9]"}, {'D', "[^0-9]"}, {'w', "[[:alnum:]_]"}, {'W', "[^[:alnum:]_]"},
        {'s', "[[:space:]]"}, {'S', "[^[:space:]]"}, {'t', "\t"}, {'n', "\n"},
    };
    for (size_t i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
        if (classes[i].escape == c) {
            t->last = 1;
            return emit(t, classes[i].ere);
        }
    }
    t->last = 0;
    if (c == '\0') {
        return fail(t, "pattern ends with a backslash");
    } else if (c == '<') {
        return emit(t, REGEX_WORD_START);
    } else if (c == '>') {
        return emit(t, REGEX_WORD_END);
    } else if (c == 'b') {
        t->slots += REGEX_WORD_BOUNDARY_GROUPS;
        return emit(t, REGEX_WORD_BOUNDARY);
    } else if (c >= '1' && c <= '9') {
        return fail(t, "back-references such as \\%c are not supported", c);
    } else if (isalnum((unsigned char)c)) {
        return fail(t, "'\\%c' is not supported; use \\d \\w \\s \\b \\< \\> or POSIX classes such as [[:alpha:]]", c);
    }
    t->last = 1;
    return emit_literal(t, c);
}

/* Copy a bracket expression, turning `\d \w \s` into members and moving escaped `] ^ -` where POSIX
 * reads them literally. t->pos is just past the opening `[`. */
static bool translate_bracket(regex_translator_t *t)
{
    size_t open = t->used;
    bool negate = peek(t, 0) == '^', close_bracket = false, caret = false, hyphen = false;
    if (!emit(t, negate ? "[^" : "[")) {
        return false;
    }
    t->pos += negate;
    size_t body = t->used;
    if (peek(t, 0) == ']') {
        close_bracket = true;
        t->pos++;
    }
    while (true) {
        if (t->pos >= t->length) {
            return fail(t, "'[' has no closing ']'");
        }
        char c = t->pattern[t->pos++];
        if (c == ']') {
            break;
        } else if (c == '[' && (peek(t, 0) == ':' || peek(t, 0) == '=' || peek(t, 0) == '.')) {
            char kind = peek(t, 0);
            size_t end = t->pos + 1;
            while (end + 1 < t->length && !(t->pattern[end] == kind && t->pattern[end + 1] == ']')) {
                end++;
            }
            if (end + 1 >= t->length) {
                return fail(t, "'[%c' has no closing '%c]'", kind, kind);
            }
            if (!emit_bytes(t, t->pattern + t->pos - 1, end + 3 - t->pos)) {
                return false;
            }
            t->pos = end + 2;
            continue;
        } else if (c != '\\') {
            if (!emit_bytes(t, &c, 1)) {
                return false;
            }
            continue;
        }
        char escaped = peek(t, 0);
        t->pos++;
        bool ok = true;
        switch (escaped) {
        case '\0':
            return fail(t, "'[' has no closing ']'");
        case 'd':
            ok = emit(t, "0-9");
            break;
        case 'w':
            ok = emit(t, "[:alnum:]_");
            break;
        case 's':
            ok = emit(t, "[:space:]");
            break;
        case 't':
            ok = emit(t, "\t");
            break;
        case 'n':
            ok = emit(t, "\n");
            break;
        case ']':
            close_bracket = true;
            break;
        case '^':
            caret = true;
            break;
        case '-':
            hyphen = true;
            break;
        case 'D':
        case 'W':
        case 'S':
            return fail(t, "'\\%c' cannot be used inside [ ]; use a negated set such as [^[:space:]]", escaped);
        default:
            if (isalnum((unsigned char)escaped)) {
                return fail(t, "'\\%c' is not supported inside [ ]", escaped);
            }
            ok = emit_bytes(t, &escaped, 1);
            break;
        }
        if (!ok) {
            return false;
        }
    }
    if (close_bracket) {
        if (!emit_bytes(t, "]", 1)) {
            return false;
        }
        memmove(t->out + body + 1, t->out + body, t->used - body - 1);
        t->out[body] = ']';
    }
    if (caret && !negate && t->used == body) {
        t->used = open;
        return emit(t, hyphen ? "[-^]" : "\\^");
    }
    if ((caret && !emit(t, "^")) || (hyphen && !emit(t, "-"))) {
        return false;
    }
    if (t->used == body) {
        return fail(t, "empty [ ]");
    }
    return emit(t, "]");
}

/* Parse `{m}`, `{m,}`, `{m,n}` or `{,n}` after the opening brace. Returns false without an error when
 * the text is not an interval, so an ERE `{` can stay literal. */
static bool parse_interval(regex_translator_t *t, unsigned *min, unsigned *max, bool *bounded)
{
    size_t pos = t->pos;
    unsigned values[2] = {0, 0};
    bool digits[2] = {false, false};
    int field = 0;
    while (pos < t->length) {
        char c = t->pattern[pos];
        if (isdigit((unsigned char)c)) {
            values[field] = values[field] * 10 + (unsigned)(c - '0');
            digits[field] = true;
            if (values[field] > REGEX_REPEAT_MAX) {
                values[field] = REGEX_REPEAT_MAX + 1;
            }
            pos++;
        } else if (c == ',' && field == 0) {
            field = 1;
            pos++;
        } else {
            break;
        }
    }
    const char *close = t->basic ? "\\}" : "}";
    if ((!digits[0] && !digits[1]) || strncmp(t->pattern + pos, close, strlen(close)) != 0 ||
            pos + strlen(close) > t->length) {
        return false;
    }
    *min = values[0];
    *bounded = field == 0 || digits[1];
    *max = field == 0 ? values[0] : values[1];
    t->pos = pos + strlen(close);
    return true;
}

static bool translate_interval(regex_translator_t *t)
{
    unsigned min = 0, max = 0;
    bool bounded = false;
    if (t->last == 0 || !parse_interval(t, &min, &max, &bounded)) {
        if (t->basic && t->last != 0) {
            return fail(t, "'\\{' starts no valid interval such as \\{2,4\\}");
        }
        t->last = 1;
        return emit(t, "\\{");
    }
    if (min > REGEX_REPEAT_MAX || (bounded && (max > REGEX_REPEAT_MAX || max < min))) {
        return fail(t, "invalid interval; counts must be ordered and at most %d", REGEX_REPEAT_MAX);
    }
    uint32_t product = t->last * (bounded ? max : min + 1);
    if (product > REGEX_REPEAT_BUDGET) {
        return fail(t, "repetition is too large; nested counts may multiply to at most %d", REGEX_REPEAT_BUDGET);
    }
    if (product > t->inner[t->depth]) {
        t->inner[t->depth] = product;
    }
    t->last = product;
    char text[24];
    if (!bounded) {
        snprintf(text, sizeof(text), "{%u,}", min);
    } else if (min == max) {
        snprintf(text, sizeof(text), "{%u}", min);
    } else {
        snprintf(text, sizeof(text), "{%u,%u}", min, max);
    }
    return emit(t, text) && reject_lazy(t);
}

static bool translate_token(regex_translator_t *t, regex_token_t token, char c, bool *at_start)
{
    bool start = *at_start;
    *at_start = false;
    switch (token) {
    case TOKEN_LITERAL:
        t->last = 1;
        return emit_literal(t, c);
    case TOKEN_ESCAPE:
        return translate_escape(t, c);
    case TOKEN_ANY:
        t->last = 1;
        return emit(t, ".");
    case TOKEN_BRACKET:
        t->last = 1;
        return translate_bracket(t);
    case TOKEN_CARET:
        if (t->basic && !start) {
            t->last = 1;
            return emit(t, "\\^");
        }
        *at_start = start;
        t->last = 0;
        return emit(t, "^");
    case TOKEN_DOLLAR:
        if (t->basic && !at_branch_end(t)) {
            t->last = 1;
            return emit(t, "\\$");
        }
        t->last = 0;
        return emit(t, "$");
    case TOKEN_GROUP_OPEN:
        if (peek(t, 0) == '?') {
            return fail(t, "(?...) groups are Perl syntax; use plain ( )");
        }
        if (t->depth == REGEX_DEPTH_MAX) {
            return fail(t, "groups nest deeper than %d", REGEX_DEPTH_MAX);
        }
        t->slots++;
        if (++t->groups <= REGEX_CAPTURES_MAX) {
            if (t->slots >= REGEX_SLOTS_MAX) {
                return fail(t, "too many \\b before group %u", (unsigned)t->groups);
            }
            t->capture_slot[t->groups - 1] = (uint8_t)t->slots;
        }
        t->inner[++t->depth] = 1;
        *at_start = true;
        t->last = 0;
        return emit(t, "(");
    case TOKEN_GROUP_CLOSE: {
        if (t->depth == 0) {
            return fail(t, "')' has no matching '('");
        }
        uint32_t closed = t->inner[t->depth--];
        if (closed > t->inner[t->depth]) {
            t->inner[t->depth] = closed;
        }
        t->last = closed;
        return emit(t, ")");
    }
    case TOKEN_ALTERNATION:
        *at_start = true;
        t->last = 0;
        return emit(t, "|");
    case TOKEN_STAR:
    case TOKEN_PLUS:
    case TOKEN_QUESTION:
        if (t->last == 0) {
            t->last = 1;
            return emit_literal(t, c);
        }
        return emit_bytes(t, &c, 1) && reject_lazy(t);
    case TOKEN_INTERVAL:
        return translate_interval(t);
    }
    return fail(t, "internal error");
}

static bool translate(regex_translator_t *t)
{
    bool at_start = true;
    while (t->pos < t->length) {
        char c;
        regex_token_t token = next_token(t, &c);
        if (!translate_token(t, token, c, &at_start)) {
            return false;
        }
    }
    if (t->depth > 0) {
        return fail(t, "'(' has no matching ')'");
    }
    t->out[t->used] = '\0';
    return true;
}

static bool option_flag(lua_State *L, int index, const char *name)
{
    lua_getfield(L, index, name);
    luaL_argexpected(L, lua_isnil(L, -1) || lua_isboolean(L, -1), index, "boolean basic and icase options");
    bool value = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return value;
}

static void check_options(lua_State *L, int index)
{
    lua_pushnil(L);
    while (lua_next(L, index)) {
        const char *key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "";
        if (strcmp(key, "basic") != 0 && strcmp(key, "icase") != 0) {
            luaL_error(L, "regex: unknown option '%s'; use basic or icase", key);
        }
        lua_pop(L, 1);
    }
}

static int regex_invalid(lua_State *L, const char *message)
{
    char text[REGEX_ERROR_MAX + 16];
    snprintf(text, sizeof(text), "invalid regex: %s", message);
    return claw_lua_module_error(L, "invalid_pattern", text);
}

static bool regex_fits(const regex_usage_t *usage, size_t cost)
{
    return usage->count < REGEX_LIVE_MAX && cost <= REGEX_COST_MAX - usage->cost;
}

int runtime_regex_new(lua_State *L)
{
    size_t length = 0;
    const char *pattern = luaL_checklstring(L, 1, &length);
    bool basic = false, icase = false;
    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        check_options(L, 2);
        basic = option_flag(L, 2, "basic");
        icase = option_flag(L, 2, "icase");
    }
    if (length > REGEX_PATTERN_MAX) {
        char message[REGEX_ERROR_MAX];
        snprintf(message, sizeof(message), "pattern exceeds %d bytes", REGEX_PATTERN_MAX);
        return regex_invalid(L, message);
    }
    if (memchr(pattern, '\0', length)) {
        return regex_invalid(L, "pattern contains a NUL byte");
    }

    regex_object_t *object = lua_newuserdatauv(L, sizeof(*object), 0);
    memset(object, 0, sizeof(*object));
    luaL_setmetatable(L, REGEX_METATABLE);
    regex_translator_t t = {
        .pattern = pattern,
        .length = length,
        .basic = basic,
        .capacity = length * REGEX_EXPANSION_MAX + 1,
        .inner = {1},
    };
    t.out = lua_newuserdatauv(L, t.capacity, 0);
    if (!translate(&t)) {
        return regex_invalid(L, t.error);
    }
    if (t.used == 0) {
        object->empty = true;
        lua_pop(L, 1);
        return 1;
    }
    // libc allocates outside Lua's allocator. Reclaim unreachable expressions before rejecting a job.
    luaL_getmetatable(L, REGEX_METATABLE);
    lua_getfield(L, -1, "usage");
    regex_usage_t *usage = lua_touserdata(L, -1);
    lua_pop(L, 2);
    size_t cost = t.used * t.inner[0];
    if (!usage) {
        return luaL_error(L, "regex is not initialized");
    }
    if (!regex_fits(usage, cost)) {
        lua_gc(L, LUA_GCCOLLECT);
        if (!regex_fits(usage, cost)) {
            return claw_lua_module_error(L, "resource_limit", "too many or too complex live regular expressions");
        }
    }
    int rc = regcomp(&object->compiled, t.out, REG_EXTENDED | (icase ? REG_ICASE : 0));
    if (rc != 0) {
        char message[REGEX_ERROR_MAX];
        regerror(rc, &object->compiled, message, sizeof(message));
        return regex_invalid(L, message);
    }
    usage->count++;
    usage->cost += cost;
    object->usage = usage;
    object->cost = cost;
    object->groups = t.groups;
    memcpy(object->capture_slot, t.capture_slot, sizeof(object->capture_slot));
    lua_pop(L, 1);
    return 1;
}

static regex_object_t *check_open(lua_State *L)
{
    regex_object_t *object = luaL_checkudata(L, 1, REGEX_METATABLE);
    luaL_argcheck(L, object->usage || object->empty, 1, "regex is closed");
    return object;
}

static int regex_find(lua_State *L)
{
    regex_object_t *object = check_open(L);
    size_t length = 0;
    const char *text = luaL_checklstring(L, 2, &length);
    lua_Integer init = luaL_optinteger(L, 3, 1);
    luaL_argcheck(L, init >= 1, 3, "start position must be at least 1");
    if ((lua_Unsigned)init > length + 1) {
        lua_pushnil(L);
        return 1;
    }
    if (object->empty) {
        lua_pushinteger(L, init);
        lua_pushinteger(L, init - 1);
        return 2;
    }
    size_t captures = object->groups < REGEX_CAPTURES_MAX ? object->groups : REGEX_CAPTURES_MAX;
    size_t slots = captures > 0 ? object->capture_slot[captures - 1] + 1 : 1;
    regmatch_t match[REGEX_SLOTS_MAX];
    match[0].rm_so = (regoff_t)(init - 1);
    match[0].rm_eo = (regoff_t)length;
    int rc = regexec(&object->compiled, text, slots, match, REG_STARTEND | (init > 1 ? REG_NOTBOL : 0));
    if (rc == REG_NOMATCH) {
        lua_pushnil(L);
        return 1;
    }
    if (rc != 0) {
        char message[REGEX_ERROR_MAX];
        regerror(rc, &object->compiled, message, sizeof(message));
        return luaL_error(L, "regex: %s", message);
    }
    luaL_checkstack(L, (int)captures + 2, NULL);
    lua_pushinteger(L, (lua_Integer)match[0].rm_so + 1);
    lua_pushinteger(L, (lua_Integer)match[0].rm_eo);
    for (size_t i = 0; i < captures; i++) {
        const regmatch_t *capture = &match[object->capture_slot[i]];
        if (capture->rm_so < 0) {
            lua_pushboolean(L, false);
        } else {
            lua_pushlstring(L, text + capture->rm_so, (size_t)(capture->rm_eo - capture->rm_so));
        }
    }
    return (int)captures + 2;
}

static int regex_groups(lua_State *L)
{
    lua_pushinteger(L, (lua_Integer)check_open(L)->groups);
    return 1;
}

static int regex_close(lua_State *L)
{
    regex_object_t *object = luaL_checkudata(L, 1, REGEX_METATABLE);
    if (object->usage) {
        regfree(&object->compiled);
        object->usage->count--;
        object->usage->cost -= object->cost;
        object->usage = NULL;
    }
    object->empty = false;
    return 0;
}

void runtime_regex_init(lua_State *L)
{
    static const luaL_Reg methods[] = {
        {"find", regex_find}, {"groups", regex_groups}, {"close", regex_close}, {NULL, NULL}
    };
    if (luaL_newmetatable(L, REGEX_METATABLE)) {
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "__metatable");
        regex_usage_t *usage = lua_newuserdatauv(L, sizeof(*usage), 0);
        *usage = (regex_usage_t) {
            0
        };
        lua_setfield(L, -2, "usage");
        luaL_newlib(L, methods);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, regex_close);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, regex_close);
        lua_setfield(L, -2, "__close");
    }
    lua_pop(L, 1);
}
