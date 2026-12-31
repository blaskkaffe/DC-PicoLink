/* FreeRTOS as far as dcnet.c uses it, on pthreads (host test) */
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY 0xFFFFFFFFu
#define pdMS_TO_TICKS(ms) ((ms) / 10)
typedef unsigned UBaseType_t; typedef int BaseType_t; typedef uint32_t TickType_t; typedef void (*TaskFunction_t)(void *);
