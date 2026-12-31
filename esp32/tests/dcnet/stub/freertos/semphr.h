#pragma once
typedef pthread_mutex_t *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { SemaphoreHandle_t m = malloc(sizeof *m); pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK); pthread_mutex_init(m, &a); return m; }
static inline int xSemaphoreTake(SemaphoreHandle_t m, uint32_t t) { (void)t; if (pthread_mutex_lock(m)) abort(); return 1; }   /* taken twice by one task = a hang on the ESP32 */
static inline int xSemaphoreGive(SemaphoreHandle_t m) { if (pthread_mutex_unlock(m)) abort(); return 1; }
