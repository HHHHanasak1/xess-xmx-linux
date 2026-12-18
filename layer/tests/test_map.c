/* test_map.c - struct xlmap (src/map.h), whose lookups take no lock: against a model on one thread, then lookups on
 * several threads while another thread adds and removes other keys, so that slots are taken again and tables are
 * replaced. tests/build.sh also builds it with -fsanitize=thread where the compiler has it.
 * test_map [seconds for the threads, default 1] */
#define _GNU_SOURCE
#include "../src/map.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static atomic_int fails;
#define CHECK(c) do { if (!(c) && atomic_fetch_add(&fails, 1) < 20) \
   fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } while (0)

static uint64_t
rnd(uint64_t *s)
{
   *s ^= *s << 13;
   *s ^= *s >> 7;
   *s ^= *s << 17;
   return *s;
}

static int odd(void *v, void *u) { (void)u; return ((uintptr_t)v >> 4) & 1; }
static void count(void *v, void *u) { (void)v; ++*(unsigned *)u; }

/* random changes and lookups of 4096 keys against an array: slots used again, the table replaced by a larger one and
 * by one of the same size without its removed keys */
static void
model(void)
{
   enum { N = 4096 };
   static void *want[N];
   static struct xlmap m = XLMAP_INIT;
   uint64_t s = 0x243f6a8885a308d3ull;
   CHECK(xlmap_get(&m, 7) == NULL && xlmap_take(&m, 7) == NULL);
   for (unsigned step = 0; step < 3000000; step++) {
      const unsigned i = (unsigned)(rnd(&s) % (step < 1500000 ? N : N / 8));
      const uint64_t k = (uint64_t)i * 0x9e3779b97f4a7c15ull | 1;   /* never 0 nor ~0 */
      const unsigned op = (unsigned)(rnd(&s) % 8);
      if (op < 3) {
         void *v = (void *)(uintptr_t)(rnd(&s) << 3 | 8);
         CHECK(xlmap_put(&m, k, v) == want[i]);
         want[i] = v;
      } else if (op < 5) {
         CHECK(xlmap_take(&m, k) == want[i]);
         want[i] = NULL;
      } else {
         CHECK(xlmap_get(&m, k) == want[i]);
      }
      if (step % 250000 == 0) {
         unsigned taken = 0, odd_want = 0;
         for (unsigned j = 0; j < N; j++)
            if (want[j] && odd(want[j], NULL)) {
               odd_want++;
               want[j] = NULL;
            }
         xlmap_take_if(&m, odd, count, &taken);
         CHECK(taken == odd_want);
      }
   }
   for (unsigned j = 0; j < N; j++)
      CHECK(xlmap_get(&m, (uint64_t)j * 0x9e3779b97f4a7c15ull | 1) == want[j]);
   /* keys that come and go and are never the same twice (2000 at a time): removed slots are made EMPTY where they can
    * be, so that a million of them replace the table only a few times (each table is kept) */
   static struct xlmap c = XLMAP_INIT;
   static uint64_t live[2000];
   uint64_t next = 1;
   for (unsigned j = 0; j < 2000; j++) {
      live[j] = next++ * 0x9e3779b97f4a7c15ull;
      xlmap_put(&c, live[j], &live[j]);
   }
   const unsigned t0 = xlmap_tables(&c);
   for (unsigned step = 0; step < 1000000; step++) {
      const unsigned j = (unsigned)(rnd(&s) % 2000);
      CHECK(xlmap_take(&c, live[j]) == &live[j]);
      live[j] = next++ * 0x9e3779b97f4a7c15ull;
      xlmap_put(&c, live[j], &live[j]);
   }
   for (unsigned j = 0; j < 2000; j++)
      CHECK(xlmap_get(&c, live[j]) == &live[j]);
   printf("test_map: a million keys through a map of 2000: %u tables (%u before)\n", xlmap_tables(&c), t0);
   CHECK(xlmap_tables(&c) <= t0 + 2);
}

/* ---- threads: readers look up keys that stay (as a recording thread looks up a pipeline that lives), and the key
 * the writer added last, once it was handed over to them; the writer adds and removes other keys meanwhile ---- */
enum { STABLE = 3000, READERS = 6, CHURN = 20000 };
static struct xlmap tm = XLMAP_INIT;
static uint64_t stable_val[STABLE];
static atomic_bool stop;
static _Atomic uint64_t published;   /* a key the writer added (never removed), with the value key ^ 0x5555 */
static atomic_ulong lookups;

static uint64_t skey(unsigned i) { return 0x1000 + (uint64_t)i * 16; }

static void *
reader(void *arg)
{
   uint64_t s = 0x9e3779b97f4a7c15ull * (uintptr_t)arg + 1;
   unsigned long n = 0;
   while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
      const unsigned i = (unsigned)(rnd(&s) % STABLE);
      CHECK(xlmap_get(&tm, skey(i)) == &stable_val[i]);
      const uint64_t k = atomic_load_explicit(&published, memory_order_acquire);
      if (k)
         CHECK((uintptr_t)xlmap_get(&tm, k) == (k ^ 0x5555));
      n += 2;
   }
   atomic_fetch_add(&lookups, n);
   return NULL;
}

static void *
writer(void *arg)
{
   (void)arg;
   uint64_t s = 12345, fresh = 0;
   static bool in[CHURN];
   while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
      const unsigned i = (unsigned)(rnd(&s) % CHURN);
      const uint64_t k = 0x100000000ull + (uint64_t)i * 8;
      if (in[i] && rnd(&s) % 2) {
         CHECK((uintptr_t)xlmap_take(&tm, k) == (k ^ 0x5555));
         in[i] = false;
      } else {
         xlmap_put(&tm, k, (void *)(uintptr_t)(k ^ 0x5555));
         in[i] = true;
      }
      if (fresh < 200000 && rnd(&s) % 4 == 0) {
         const uint64_t f = 0x200000000ull + fresh++ * 8;
         xlmap_put(&tm, f, (void *)(uintptr_t)(f ^ 0x5555));
         atomic_store_explicit(&published, f, memory_order_release);
      }
   }
   return NULL;
}

int
main(int argc, char **argv)
{
   const double secs = argc > 1 ? atof(argv[1]) : 1.0;
   model();
   for (unsigned i = 0; i < STABLE; i++)
      xlmap_put(&tm, skey(i), &stable_val[i]);
   pthread_t r[READERS], w;
   for (uintptr_t i = 0; i < READERS; i++)
      pthread_create(&r[i], NULL, reader, (void *)(i + 1));
   pthread_create(&w, NULL, writer, NULL);
   const struct timespec ts = { (time_t)secs, (long)((secs - (double)(time_t)secs) * 1e9) };
   nanosleep(&ts, NULL);
   atomic_store(&stop, true);
   for (unsigned i = 0; i < READERS; i++)
      pthread_join(r[i], NULL);
   pthread_join(w, NULL);
   for (unsigned i = 0; i < STABLE; i++)
      CHECK(xlmap_take(&tm, skey(i)) == &stable_val[i]);
   const int f = atomic_load(&fails);
   if (f)
      printf("test_map: %d failure(s)\n", f);
   else
      printf("test_map: all passed (%lu lookups on %d threads)\n", atomic_load(&lookups), READERS);
   return f != 0;
}
