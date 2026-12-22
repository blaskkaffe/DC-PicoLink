#pragma once
#include <stdio.h>
#define DBG_DEBUG 0
#define DBG_ERROR 1
#define dbglog(l, ...) printf(__VA_ARGS__)
