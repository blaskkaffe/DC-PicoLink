#pragma once
typedef int mutex_t;
#define MUTEX_TYPE_NORMAL 0
#define mutex_init(m,t) ((void)(t),*(m)=0)
#define mutex_destroy(m) ((void)(m))
static inline int mutex_lock(mutex_t*m){*m=1;return 0;} static inline int mutex_unlock(mutex_t*m){*m=0;return 0;}
