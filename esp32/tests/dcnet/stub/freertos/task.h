#pragma once
typedef struct { pthread_t t; pthread_mutex_t m; pthread_cond_t c; unsigned n; TaskFunction_t fn; void *arg; } *TaskHandle_t;
static __thread TaskHandle_t stub_self;
static void *stub_run(void *p) { stub_self = p; stub_self->fn(stub_self->arg); return NULL; }
static inline int xTaskCreate(TaskFunction_t fn, const char *name, uint32_t st, void *arg, unsigned prio, TaskHandle_t *h) {
    (void)name; (void)st; (void)prio;
    TaskHandle_t t = calloc(1, sizeof *t); pthread_mutex_init(&t->m, NULL); pthread_cond_init(&t->c, NULL); t->fn = fn; t->arg = arg;
    if (h) *h = t;
    return pthread_create(&t->t, NULL, stub_run, t) == 0;
}
static inline unsigned ulTaskNotifyTake(int clear, uint32_t w) { (void)w; TaskHandle_t t = stub_self; pthread_mutex_lock(&t->m); while (!t->n) pthread_cond_wait(&t->c, &t->m); unsigned n = t->n; t->n = clear ? 0 : n - 1; pthread_mutex_unlock(&t->m); return n; }
static inline void xTaskNotifyGive(TaskHandle_t t) { pthread_mutex_lock(&t->m); t->n++; pthread_cond_signal(&t->c); pthread_mutex_unlock(&t->m); }
static inline void vTaskDelay(uint32_t ticks) { struct timespec s = { ticks / 100, (long)(ticks % 100) * 10000000L }; nanosleep(&s, NULL); }
