#pragma once
#include <netdb.h>
int test_getaddrinfo(const char *n, const char *s, const struct addrinfo *h, struct addrinfo **r);
#define getaddrinfo test_getaddrinfo
