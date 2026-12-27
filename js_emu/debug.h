#ifndef __DEBUG_H__
#define __DEBUG_H__

#include <cstdio>
#include <cstdlib>

#ifdef DEBUG
#	define DMSG(e,...) printf(__PRETTY_FUNCTION__ "] " e, ##__VA_ARGS__)
#else
#	define DMSG(e,...) do{} while(0)
#endif

#endif
