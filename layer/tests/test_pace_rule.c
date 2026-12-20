/* test_pace_rule.c - the rule of XMX_LAYER_PACE (src/pace.c, included) that turns the pacing on and off, fed with
 * made-up times at which images become ready, without threads or a driver:
 *  1. frame generation's images (pairs 0.3 ms apart, 7 ms between images on average): on at the 8th check, as before
 *     the hold, and on for good;
 *  2. images that come in pairs while the pacing is off and evenly while it is on (what pacing did to Forza Horizon
 *     6's ready times): the rule changes state a few times, the hold grows to 60 s, nearly every image is paced;
 *  3. then even images for good (frame generation turned off): off after the hold, the presents pass through 5 s
 *     later, and the next deferral starts with no hold;
 *  4. A/B stretches (XMX_LAYER_PACE_AB): holding the pacing off and allowing it again is no flap.
 * It prints what it found and returns 1 on a failure. */
#include "../src/pace.c"

static int fails, switches;

#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAILED: " __VA_ARGS__); printf("\n"); } } while (0)

/* one image ready at t (ns): the watcher's part */
static void
feed(struct xpace *p, uint64_t t)
{
   const bool was = p->active;
   p->hist[p->hpos] = t;
   p->hpos = (p->hpos + 1) % NHIST;
   if (p->nhist < NHIST)
      p->nhist++;
   classify(p);
   switches += was != p->active;
}

/* the next ready time: in pairs (0.3 ms, then 13.7 ms) or even (7 ms) */
static uint64_t
next(uint64_t t, bool pairs, unsigned i)
{
   return t + (pairs ? (i % 2 ? 300000ull : 13700000ull) : 7000000ull);
}

static struct xpace *
make(double ab_s)
{
   struct xpace *p = calloc(1, sizeof(*p));
   pthread_mutex_init(&p->m, NULL);
   p->mode = 1;
   p->armed = true;
   p->K = 0.97;
   p->ab_ns = (uint64_t)(ab_s * 1e9);
   p->log = getenv("TEST_PACE_RULE_LOG") ? fopen(getenv("TEST_PACE_RULE_LOG"), "a") : NULL;
   return p;
}

int
main(void)
{
   /* 1 */
   struct xpace *p = make(0);
   uint64_t t = 1000 * MS;
   unsigned i, on_at = 0;
   switches = 0;
   for (i = 0; i < 60000 / 7; i++) {
      feed(p, t = next(t, true, i));
      if (p->active && !on_at)
         on_at = i + 1;
   }
   printf("test_pace_rule: frame generation's images: on at image %u (the 8th check), %d switches in 60 s\n", on_at,
          switches);
   CHECK(on_at == NHIST + 7 && switches == 1, "on at image %u, %d switches", on_at, switches);
   /* 2 */
   free(p);
   p = make(0);
   switches = 0;
   unsigned paced = 0, n = 0;
   for (i = 0; t < 121000 * MS; i++, n++) {
      feed(p, t = next(t, !p->active, i));
      paced += p->active;
   }
   printf("test_pace_rule: pacing evens out the images: %d switches in 120 s (%u times on again within 5 s), hold "
          "%.0f s, %.1f%% of the images paced\n", switches, p->flaps, p->off_hold / 1e9, 100.0 * paced / n);
   CHECK(switches <= 10 && p->flaps == 4 && p->off_hold == 60000 * MS && paced >= 0.9 * n,
         "%d switches, %u flaps, hold %.0f s, %u of %u paced", switches, p->flaps, p->off_hold / 1e9, paced, n);
   /* 3 */
   const uint64_t stop = t;
   uint64_t off = 0, through = 0;
   for (; t < stop + 70000 * MS && p->armed; i++) {
      feed(p, t = next(t, false, i));
      if (!p->active && !off)
         off = t;
   }
   through = p->armed ? 0 : t;
   printf("test_pace_rule: frame generation off: pacing off after %.1f s, presents through %.1f s later\n",
          off ? (off - stop) / 1e9 : -1.0, through && off ? (through - off) / 1e9 : -1.0);
   CHECK(off && off - stop <= 61000 * MS && through && through - off <= 5100 * MS, "off %.1f s, through %.1f s",
         off ? (off - stop) / 1e9 : -1.0, through && off ? (through - off) / 1e9 : -1.0);
   for (unsigned k = 0; k < 120 && !p->armed; k++)
      arm(p, (t += (k % 2 ? 300000ull : 13700000ull)));
   CHECK(p->armed && p->off_hold == 0 && p->flaps == 0, "deferred again: armed %d, hold %.0f s, flaps %u", p->armed,
         p->off_hold / 1e9, p->flaps);
   /* 4 */
   free(p);
   p = make(20);
   switches = 0;
   for (i = 0; t < stop + 200000 * MS; i++)
      feed(p, t = next(t, true, i));
   printf("test_pace_rule: A/B stretches of 20 s: %d changes, %u counted as on again within 5 s, hold %.0f s\n",
          switches, p->flaps, p->off_hold / 1e9);
   CHECK(switches >= 8 && p->flaps == 0 && p->off_hold == 0, "%d changes, %u flaps", switches, p->flaps);
   free(p);
   printf("test_pace_rule: %s\n", fails ? "FAILED" : "ok");
   return fails ? 1 : 0;
}
