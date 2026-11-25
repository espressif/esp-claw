/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stddef.h>
#include <sys/types.h>
typedef char *linenoiseHintsCallback(const char *, int *, int *);
void linenoiseSetReadFunction(ssize_t (*)(int, void *, size_t));
void linenoiseSetReadCharacteristics(void);
void linenoiseSetDumbMode(int);
int linenoiseProbe(void);
void linenoiseSetMultiLine(int);
void linenoiseSetCompletionCallback(void (*)(const char *, void *));
void linenoiseSetHintsCallback(linenoiseHintsCallback *);
int linenoiseSetMaxLineLen(size_t);
int linenoiseHistorySetMaxLen(int);
int linenoiseHistoryAdd(const char *);
void linenoiseHistoryFree(void);
char *linenoise(const char *);
void linenoiseFree(void *);
