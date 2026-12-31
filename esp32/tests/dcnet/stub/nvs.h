#pragma once
#include <stdint.h>
typedef int nvs_handle_t; typedef int esp_err_t;
#define ESP_OK 0
#define NVS_READONLY 0
#define NVS_READWRITE 1
extern uint8_t nvs_dcnet; extern int nvs_writes;
static inline int nvs_open(const char *n, int m, nvs_handle_t *h) { (void)n; (void)m; *h = 1; return 0; }
static inline int nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v) { (void)h; if (!strcmp(k, "dcnet")) { *v = nvs_dcnet; return 0; } return 1; }
static inline int nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { (void)h; if (!strcmp(k, "dcnet")) { nvs_dcnet = v; nvs_writes++; } return 0; }
static inline int nvs_commit(nvs_handle_t h) { (void)h; return 0; }
static inline void nvs_close(nvs_handle_t h) { (void)h; }
