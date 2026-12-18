/* map.c - see map.h. Key 0 = empty, key ~0 = removed (Vulkan handles are never either). */
#define _GNU_SOURCE
#include "map.h"

#include <stdlib.h>

#define EMPTY 0
#define GONE (~(uint64_t)0)

void
xmap_init(struct xmap *m)
{
   pthread_rwlock_init(&m->lock, NULL);
   m->cap = 64;
   m->keys = calloc(m->cap, sizeof(uint64_t));
   m->vals = calloc(m->cap, sizeof(void *));
   m->used = m->live = 0;
   m->init = 1;
}

static unsigned
slot(uint64_t k, unsigned cap)
{
   k ^= k >> 33;
   k *= 0xff51afd7ed558ccdull;
   k ^= k >> 33;
   return (unsigned)k & (cap - 1);
}

static void
grow(struct xmap *m)
{
   const unsigned oc = m->cap;
   uint64_t *ok = m->keys;
   void **ov = m->vals;
   m->cap = m->live * 4 > oc ? oc * 2 : oc;
   m->keys = calloc(m->cap, sizeof(uint64_t));
   m->vals = calloc(m->cap, sizeof(void *));
   m->used = m->live = 0;
   for (unsigned i = 0; i < oc; i++)
      if (ok[i] != EMPTY && ok[i] != GONE) {
         unsigned s = slot(ok[i], m->cap);
         while (m->keys[s] != EMPTY)
            s = (s + 1) & (m->cap - 1);
         m->keys[s] = ok[i];
         m->vals[s] = ov[i];
         m->used++;
         m->live++;
      }
   free(ok);
   free(ov);
}

void
xmap_put(struct xmap *m, uint64_t k, void *v)
{
   pthread_rwlock_wrlock(&m->lock);
   if ((m->used + 1) * 2 > m->cap)
      grow(m);
   unsigned s = slot(k, m->cap), first_gone = ~0u;
   while (m->keys[s] != EMPTY && m->keys[s] != k) {
      if (m->keys[s] == GONE && first_gone == ~0u)
         first_gone = s;
      s = (s + 1) & (m->cap - 1);
   }
   if (m->keys[s] == k) {
      m->vals[s] = v;
   } else {
      if (first_gone != ~0u)
         s = first_gone;
      else
         m->used++;
      m->keys[s] = k;
      m->vals[s] = v;
      m->live++;
   }
   pthread_rwlock_unlock(&m->lock);
}

static unsigned
find(struct xmap *m, uint64_t k)
{
   unsigned s = slot(k, m->cap);
   while (m->keys[s] != EMPTY) {
      if (m->keys[s] == k)
         return s;
      s = (s + 1) & (m->cap - 1);
   }
   return ~0u;
}

void *
xmap_get(struct xmap *m, uint64_t k)
{
   pthread_rwlock_rdlock(&m->lock);
   const unsigned s = find(m, k);
   void *v = s == ~0u ? NULL : m->vals[s];
   pthread_rwlock_unlock(&m->lock);
   return v;
}

void *
xmap_take(struct xmap *m, uint64_t k)
{
   pthread_rwlock_wrlock(&m->lock);
   const unsigned s = find(m, k);
   void *v = NULL;
   if (s != ~0u) {
      v = m->vals[s];
      m->keys[s] = GONE;
      m->vals[s] = NULL;
      m->live--;
   }
   pthread_rwlock_unlock(&m->lock);
   return v;
}

void
xmap_each(struct xmap *m, void (*f)(void *v, void *user), void *user)
{
   pthread_rwlock_rdlock(&m->lock);
   for (unsigned i = 0; i < m->cap; i++)
      if (m->keys[i] != EMPTY && m->keys[i] != GONE)
         f(m->vals[i], user);
   pthread_rwlock_unlock(&m->lock);
}

void
xmap_take_if(struct xmap *m, int (*pred)(void *v, void *user), void (*f)(void *v, void *user), void *user)
{
   pthread_rwlock_wrlock(&m->lock);
   for (unsigned i = 0; i < m->cap; i++)
      if (m->keys[i] != EMPTY && m->keys[i] != GONE && pred(m->vals[i], user)) {
         void *v = m->vals[i];
         m->keys[i] = GONE;
         m->vals[i] = NULL;
         m->live--;
         f(v, user);
      }
   pthread_rwlock_unlock(&m->lock);
}

/* ---- struct xlmap: lookups without a lock ----
 * A slot's key and value are atomics. A lookup loads the table, then each key with acquire: a key it finds was
 * stored after its value (release), so the value it then loads is that key's. A removed key becomes GONE, which a
 * later insertion may take again, or EMPTY where no probe has to pass it (lclean); a table whose non-empty slots
 * would be more than half is replaced by a new one (GONE dropped), so a lookup always reaches an EMPTY slot. A
 * replaced table is never written again and never freed: a lookup that loaded it before the replacement may still
 * read it (what it finds there is the map before the change, as with any lookup that ran before it). */
struct xlmap_tab {
   struct xlmap_tab *older;   /* the table this one replaced */
   unsigned cap, used, live;  /* used: slots not EMPTY */
   struct {
      _Atomic uint64_t key;
      _Atomic(void *) val;
   } s[];
};

/* After the key in slot s was removed: if the slot after it is EMPTY, s and the GONE slots right before it become
 * EMPTY too (m->mtx held). No key lies behind them on a probe path (that path would have to cross the EMPTY slot), so
 * no lookup can miss one; and without them in `used`, removals and insertions of other keys do not fill the table
 * with GONE slots, each such table being replaced (and kept) after a while. */
static void
lclean(struct xlmap_tab *t, unsigned s)
{
   if (atomic_load_explicit(&t->s[(s + 1) & (t->cap - 1)].key, memory_order_relaxed) != EMPTY)
      return;
   while (atomic_load_explicit(&t->s[s].key, memory_order_relaxed) == GONE) {
      atomic_store_explicit(&t->s[s].key, EMPTY, memory_order_relaxed);
      t->used--;
      s = (s - 1) & (t->cap - 1);
   }
}

unsigned
xlmap_tables(struct xlmap *m)
{
   pthread_mutex_lock(&m->mtx);
   unsigned n = 0;
   for (struct xlmap_tab *t = atomic_load_explicit(&m->tab, memory_order_relaxed); t; t = t->older)
      n++;
   pthread_mutex_unlock(&m->mtx);
   return n;
}

void *
xlmap_get(struct xlmap *m, uint64_t k)
{
   struct xlmap_tab *t = atomic_load_explicit(&m->tab, memory_order_acquire);
   if (!t)
      return NULL;
   for (unsigned s = slot(k, t->cap);; s = (s + 1) & (t->cap - 1)) {
      const uint64_t sk = atomic_load_explicit(&t->s[s].key, memory_order_acquire);
      if (sk == k)
         return atomic_load_explicit(&t->s[s].val, memory_order_relaxed);
      if (sk == EMPTY)
         return NULL;
   }
}

/* the slot of k in t, ~0u if none (m->mtx held) */
static unsigned
lfind(struct xlmap_tab *t, uint64_t k)
{
   for (unsigned s = slot(k, t->cap);; s = (s + 1) & (t->cap - 1)) {
      const uint64_t sk = atomic_load_explicit(&t->s[s].key, memory_order_relaxed);
      if (sk == k)
         return s;
      if (sk == EMPTY)
         return ~0u;
   }
}

/* a new table for t's live entries, at least twice their number of slots (m->mtx held); NULL: no memory */
static struct xlmap_tab *
lgrow(struct xlmap *m, struct xlmap_tab *t)
{
   const unsigned cap = !t ? 64 : t->live * 4 > t->cap ? t->cap * 2 : t->cap;
   struct xlmap_tab *n = calloc(1, sizeof(*n) + cap * sizeof(n->s[0]));
   if (!n)
      return NULL;
   n->cap = cap;
   n->older = t;
   for (unsigned i = 0; t && i < t->cap; i++) {
      const uint64_t k = atomic_load_explicit(&t->s[i].key, memory_order_relaxed);
      if (k == EMPTY || k == GONE)
         continue;
      unsigned s = slot(k, cap);
      while (atomic_load_explicit(&n->s[s].key, memory_order_relaxed) != EMPTY)
         s = (s + 1) & (cap - 1);
      atomic_store_explicit(&n->s[s].val, atomic_load_explicit(&t->s[i].val, memory_order_relaxed),
                            memory_order_relaxed);
      atomic_store_explicit(&n->s[s].key, k, memory_order_relaxed);
      n->used++;
      n->live++;
   }
   atomic_store_explicit(&m->tab, n, memory_order_release);   /* everything above before it */
   return n;
}

void *
xlmap_put(struct xlmap *m, uint64_t k, void *v)
{
   pthread_mutex_lock(&m->mtx);
   struct xlmap_tab *t = atomic_load_explicit(&m->tab, memory_order_relaxed);
   void *old = NULL;
   unsigned s = t ? lfind(t, k) : ~0u;
   if (s != ~0u) {
      old = atomic_load_explicit(&t->s[s].val, memory_order_relaxed);
      atomic_store_explicit(&t->s[s].val, v, memory_order_release);
   } else if ((t && (t->used + 1) * 2 <= t->cap) || (t = lgrow(m, t))) {
      unsigned first_gone = ~0u;
      uint64_t sk;
      for (s = slot(k, t->cap); (sk = atomic_load_explicit(&t->s[s].key, memory_order_relaxed)) != EMPTY;
           s = (s + 1) & (t->cap - 1))
         if (sk == GONE && first_gone == ~0u)
            first_gone = s;
      if (first_gone != ~0u)
         s = first_gone;
      else
         t->used++;
      atomic_store_explicit(&t->s[s].val, v, memory_order_relaxed);
      atomic_store_explicit(&t->s[s].key, k, memory_order_release);   /* the value is there when the key is */
      t->live++;
   }
   pthread_mutex_unlock(&m->mtx);
   return old;
}

void *
xlmap_take(struct xlmap *m, uint64_t k)
{
   pthread_mutex_lock(&m->mtx);
   struct xlmap_tab *t = atomic_load_explicit(&m->tab, memory_order_relaxed);
   const unsigned s = t ? lfind(t, k) : ~0u;
   void *v = NULL;
   if (s != ~0u) {
      v = atomic_load_explicit(&t->s[s].val, memory_order_relaxed);
      atomic_store_explicit(&t->s[s].val, NULL, memory_order_relaxed);
      atomic_store_explicit(&t->s[s].key, GONE, memory_order_release);
      t->live--;
      lclean(t, s);
   }
   pthread_mutex_unlock(&m->mtx);
   return v;
}

void
xlmap_take_if(struct xlmap *m, int (*pred)(void *v, void *user), void (*f)(void *v, void *user), void *user)
{
   pthread_mutex_lock(&m->mtx);
   struct xlmap_tab *t = atomic_load_explicit(&m->tab, memory_order_relaxed);
   for (unsigned i = 0; t && i < t->cap; i++) {
      const uint64_t k = atomic_load_explicit(&t->s[i].key, memory_order_relaxed);
      void *v = atomic_load_explicit(&t->s[i].val, memory_order_relaxed);
      if (k == EMPTY || k == GONE || !pred(v, user))
         continue;
      atomic_store_explicit(&t->s[i].val, NULL, memory_order_relaxed);
      atomic_store_explicit(&t->s[i].key, GONE, memory_order_release);
      t->live--;
      lclean(t, i);
      f(v, user);
   }
   pthread_mutex_unlock(&m->mtx);
}
