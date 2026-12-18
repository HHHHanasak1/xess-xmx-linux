/* map.h - a small thread-safe map from a 64-bit handle to a pointer (open addressing, grows, tombstones). */
#pragma once
#include <stdatomic.h>
#include <stdint.h>
#include <pthread.h>

struct xmap {
   pthread_rwlock_t lock;   /* lookups share it, changes take it alone */
   uint64_t *keys;
   void **vals;
   unsigned cap, used, live;
   int init;
};

void xmap_init(struct xmap *m);
void xmap_put(struct xmap *m, uint64_t k, void *v);
void *xmap_get(struct xmap *m, uint64_t k);
void *xmap_take(struct xmap *m, uint64_t k);   /* removes and returns */

/* calls f(value, user) for every entry whose value satisfies pred, removing those entries (under the lock) */
void xmap_take_if(struct xmap *m, int (*pred)(void *v, void *user), void (*f)(void *v, void *user), void *user);
/* calls f(value, user) for every entry (under the shared lock: f must not change the map) */
void xmap_each(struct xmap *m, void (*f)(void *v, void *user), void *user);

/* The same for a map that is looked up on every draw-time call from any number of threads and changed seldom:
 * xlmap_get takes no lock, so lookups on several threads do not wait for each other (the shared counter of a reader
 * lock alone made graphics binds on four and eight threads several times slower). The changes take a mutex, one at a
 * time. A table that is half full is replaced by a new one and kept, because a lookup may still read it: the tables
 * of a map add up to about twice the last one (removed keys free their slots where no lookup has to pass them, so
 * that keys coming and going seldom force a new table: a million through a map of 2000 made one, tests/test_map.c).
 * As with struct xmap, a value can be removed (and freed by the caller) right after a lookup returned it: a thread may
 * only look up keys that no other thread removes meanwhile. */
struct xlmap_tab;
struct xlmap {
   pthread_mutex_t mtx;
   _Atomic(struct xlmap_tab *) tab;   /* NULL until the first xlmap_put */
};
#define XLMAP_INIT { PTHREAD_MUTEX_INITIALIZER, NULL }

void *xlmap_get(struct xlmap *m, uint64_t k);
void *xlmap_put(struct xlmap *m, uint64_t k, void *v);   /* returns the value it replaced, NULL if none */
void *xlmap_take(struct xlmap *m, uint64_t k);
void xlmap_take_if(struct xlmap *m, int (*pred)(void *v, void *user), void (*f)(void *v, void *user), void *user);
/* the tables the map has made, the current one and those it replaced (tests) */
unsigned xlmap_tables(struct xlmap *m);
