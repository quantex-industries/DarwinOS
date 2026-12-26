/*
 * nano_os.h — the few NanoNET platform types nanonet.h refers to. NanoApps apps
 * only hold pointers to them (the service owns the objects), so they stay
 * opaque here; NanoNET's own platform header defines them for its builds.
 */
#ifndef NANO_OS_H
#define NANO_OS_H

typedef struct nano_mutex nano_mutex_t;
typedef struct nano_log_ring nano_log_ring_t;

#endif
