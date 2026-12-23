/* test_pace_rule.c - the rule of XMX_LAYER_PACE (src/pace.c, included) that turns the pacing on and off, fed with
 * made-up times at which images become ready, without threads or a driver:
 *  1. frame generation's images (pairs 0.3 ms apart, 7 ms between images on average): on at the 8th check, as before
 *     the hold, and on for good;
 *  2. images that come in pairs while the pacing is off and evenly while it is on (what pacing did to Forza Horizon
 *     6's ready times): the rule changes state a few times, the hold grows to 60 s, nearly every image is paced;
 *  3. then even images for good (frame generation turned off): off after the hold, the presents pass through 5 s
 *     later, and the next deferral starts with no hold;
 *  4. A/B stretches (XMX_LAYER_PACE_AB): holding the pacing off and allowing it again is no flap;
 *  5. the release, with made-up presents, present waits and the presenter's steps: at the frame latency (U unfinished
 *     presents at a call, the most seen or the floor) a Present waits for the oldest; with XMX_LAYER_PACE_RELEASE=2,
 *     held made, it is released (the images made only, in order), not made yet, once it is made; a present while that
 *     one is unfinished makes the release "not needed" and the estimate rises; nothing before the first present wait
 *     returns, nor from ids without waits (the ring full); the floor; release off and the default (1) count what would
 *     have been there; an acquire waiting while an image is held made (the default): the oldest image of that swap
 *     chain only, XMX_LAYER_PACE_RELEASE_ALL=1 every one; a stall line once, with what waits where;
 *  6. the GPU figures: xe's and i915's fdinfo read, the DRM clients found (one file each) in made-up /proc files, the
 *     busy share between two samples, the idle time while held back, the sampler thread started and stopped;
 *  7. the time between images (image_time), which the images are spaced by: that of the rendered frames at 2x, 3x and
 *     4x where a frame's images come at once; the same after one gap of 150 ms, with every hold as before it; a faster
 *     frame rate followed within 12 images, a slower one within 30; even images with a gap of 1.6 s are not taken for
 *     frame generation's, neither by the rule nor by the calls;
 *  8. a game that waits for the held images itself (pace_step): back at its frame rate within half a second after one
 *     frame of 400 ms and after half a second at half the rate, at 2x, 3x and 4x;
 *  9. SteamOS's frame limit: its file read (limit_floor); faster images go out at the display's rate, whatever the
 *     wake-ups are late by, slower ones at once (limit_slot).
 * It prints what it found and returns 1 on a failure. */
#include "../src/pace.c"
#include <sys/stat.h>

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

/* ---- part 7: the layer's queue, its presenter and the application's present waits, by hand ---- */
static struct xpace *
make7(unsigned floor, int release)
{
   struct xpace *p = make(0);
   pthread_cond_init(&p->cv, NULL);
   pthread_cond_init(&p->rcv, NULL);
   p->release = release;
   p->release_one = true;   /* as xpace_create makes it without XMX_LAYER_PACE_RELEASE_ALL */
   p->lat_floor = floor;
   p->active = true;
   p->sws[0].h = (VkSwapchainKHR)(uintptr_t)0x77;
   return p;
}

/* vkQueuePresentKHR of the present `id`, deferred: its job queued (its image made or not yet), then the call counted */
static uint64_t
call7(struct xpace *p, uint64_t id, bool made, uint64_t t)
{
   struct psw *s = &p->sws[0];
   struct pjob *j = &p->jobs[p->tail % NJOB];
   memset(j, 0, sizeof(*j));
   j->s = s;
   j->has_id = true;
   j->id = id;
   j->watched = made;
   j->ready = made ? t : 0;
   pthread_mutex_lock(&p->m);
   s->pending++;
   p->tail++;
   track_call(p, s, id, p->tail, t);
   pthread_mutex_unlock(&p->m);
   return p->tail - 1;
}

/* the image of job k made: the presenter's step where it would hold it (presenter_main) */
static void
made7(struct xpace *p, uint64_t k, uint64_t t)
{
   pthread_mutex_lock(&p->m);
   p->jobs[k % NJOB].watched = true;
   p->jobs[k % NJOB].ready = t;
   if (k == p->head)
      want_now(p, &p->jobs[k % NJOB], t);
   pthread_mutex_unlock(&p->m);
}

/* the presenter presents the head job */
static void
out7(struct xpace *p, uint64_t t)
{
   pthread_mutex_lock(&p->m);
   present_done(p, &p->jobs[p->head % NJOB], t);
   pthread_mutex_unlock(&p->m);
}

/* the application's present wait for `id` (begun before) returned at t */
static void
done7(struct xpace *p, uint64_t id, uint64_t t)
{
   present_wait_begin(p, p->sws[0].h, id, t);
   present_wait_end(p, p->sws[0].h, id, VK_SUCCESS, t);
}

/* ---- part 8: made-up /proc files ---- */
static char groot[256];

static void
gfile(const char *name, const char *text)
{
   char path[512];
   snprintf(path, sizeof(path), "%s/%s", groot, name);
   FILE *f = fopen(path, "w");
   if (f) {
      fputs(text, f);
      fclose(f);
   }
}

static void
glink(const char *fd, const char *target)
{
   char path[512];
   snprintf(path, sizeof(path), "%s/fd/%s", groot, fd);
   remove(path);
   if (symlink(target, path))
      printf("test_pace_rule: symlink %s failed\n", path);
}

static void
gxe(const char *name, uint64_t id, uint64_t rcs, uint64_t ccs, uint64_t total)
{
   char t[1024];
   const unsigned long long i = id, r = rcs, c = ccs, n = total;
   snprintf(t, sizeof(t),
            "pos:\t0\nflags:\t02100002\nmnt_id:\t26\nino:\t1081\ndrm-driver:\txe\ndrm-client-id:\t%llu\n"
            "drm-pdev:\t0000:00:02.0\ndrm-total-system0:\t1056 KiB\ndrm-shared-system0:\t0\ndrm-active-system0:\t0\n"
            "drm-resident-system0:\t1056 KiB\ndrm-cycles-rcs:\t%llu\ndrm-total-cycles-rcs:\t%llu\n"
            "drm-cycles-bcs:\t777\ndrm-total-cycles-bcs:\t%llu\ndrm-cycles-vcs:\t0\ndrm-total-cycles-vcs:\t%llu\n"
            "drm-cycles-ccs:\t%llu\ndrm-total-cycles-ccs:\t%llu\ndrm-engine-capacity-ccs:\t2\n", i, r, n, n, n, c, n);
   gfile(name, t);
}

static void
gi915(const char *name, uint64_t id, uint64_t render_ns)
{
   char t[512];
   snprintf(t, sizeof(t),
            "pos:\t0\nflags:\t02100002\ndrm-driver:\ti915\ndrm-pdev:\t0000:03:00.0\ndrm-client-id:\t%llu\n"
            "drm-engine-render:\t%llu ns\ndrm-engine-copy:\t5 ns\ndrm-engine-video:\t0 ns\n"
            "drm-engine-capacity-video:\t2\ndrm-engine-video-enhance:\t0 ns\n", (unsigned long long)id,
            (unsigned long long)render_ns);
   gfile(name, t);
}

/* ---- part 7: n rendered frames of `frame` ns, their x images made 0.3 ms apart; the times between images and the
 * holds they give ---- */
struct seen { double lo, hi, hold; unsigned cuts; };
static uint64_t
fg_frames(struct xpace *p, uint64_t t, unsigned n, unsigned x, uint64_t frame, struct seen *w)
{
   *w = (struct seen){ .lo = 1e9 };
   for (unsigned i = 0; i < n * x; i++) {
      const uint64_t r = t + i / x * frame + i % x * 300000ull;
      feed(p, r);
      bool cut;
      p->last_out = pace_target(p, p->last_out, r, true, &cut);
      const double hold = (double)(p->last_out - r) / 1e6;
      w->lo = p->T < w->lo ? p->T : w->lo;
      w->hi = p->T > w->hi ? p->T : w->hi;
      w->hold = hold > w->hold ? hold : w->hold;
      w->cuts += cut;
   }
   return t + n * frame;
}

/* ---- part 8 of the list above: a game whose GPU needs `frame` ns for a frame of x images, and `slow` times that for n
 * frames in a row; a frame begins when the images of two frames before it are on the screen, 3 ms after they went out.
 * How long after the slow ones, ms, 12 images in a row come at its rate again ---- */
static double
back_after(unsigned x, uint64_t frame, unsigned slow, unsigned n)
{
   struct xpace *p = make(0);
   uint64_t shown[16] = { 0 }, outs[12] = { 0 }, start = 0, done = 1000 * MS, to = 0;
   const unsigned from = 300;
   double back = -1;
   for (unsigned i = 2; back < 0 && i < 3000; i++) {
      for (unsigned k = 0; k < x; k++)
         start = shown[((i - 2) * x + k) % 16] > start ? shown[((i - 2) * x + k) % 16] : start;
      done = (start > done ? start : done) + (i >= from && i < from + n ? slow : 1) * frame;
      to = i == from + n - 1 ? done : to;
      for (unsigned k = 0; k < x; k++) {
         const unsigned m = i * x + k;
         const uint64_t r = done + k * 300000ull;
         bool cut;
         feed(p, r);
         const uint64_t out = p->active ? pace_target(p, p->last_out, r, true, &cut) : r;
         if (back < 0 && to && outs[m % 12] >= to && out - outs[m % 12] < 12 * frame / x * 105 / 100)
            back = (double)(outs[m % 12] - to) / 1e6;
         p->last_out = outs[m % 12] = out;
         shown[m % 16] = out + 3 * MS;
      }
   }
   free(p);
   return back;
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
   /* 5a: the floor 3, release at the frame latency (XMX_LAYER_PACE_RELEASE=2): ids 1, 2, 3, 4 called; 1 out and
    * shown before 2 is called */
   p = make7(3, 2);
   struct psw *s = &p->sws[0];
   t = 1000 * MS;
   call7(p, 1, true, t);
   const bool quiet = !p->sws[0].blk_id && !p->tc.rel_pw;   /* no present wait returned yet: nothing follows from ids */
   out7(p, t += MS);
   done7(p, 1, t);
   CHECK(quiet && s->waits == 1 && !s->npid && s->done == 1, "5a: first wait: waits %u, %u unfinished, done %llu",
         s->waits, s->npid, (unsigned long long)s->done);
   const uint64_t k2 = call7(p, 2, true, t += MS);
   const uint64_t k3 = call7(p, 3, false, t += MS);
   CHECK(!p->tc.rel_pw && !s->blk_id, "5a: U 2 below the floor: blk %llu", (unsigned long long)s->blk_id);
   const uint64_t k4 = call7(p, 4, false, t += MS);
   /* U 3: the Present waits for 2, which the layer holds made: 2 goes now, 3 and 4 (not made) stay */
   CHECK(s->blk_id == 2 && p->tc.rel_pw == 1 && p->tc.rel_img == 1 && p->rel_to == k2 + 1 && s->hb_from && k4 == k3 + 1,
         "5a: at the frame latency: blk %llu, releases %u, images %u, released to %llu (job of 2: %llu)",
         (unsigned long long)s->blk_id, p->tc.rel_pw, p->tc.rel_img, (unsigned long long)p->rel_to,
         (unsigned long long)k2);
   out7(p, t += 100000);
   CHECK(!s->hb_from && p->tc.blk > 0.099 && p->tc.blk < 0.101, "5a: held back %.3f ms (0.1)", p->tc.blk);
   done7(p, 2, t += MS);
   CHECK(!s->blk_id && p->tc.flw > 0.9, "5a: the Present returned: blk %llu, waited %.2f ms",
         (unsigned long long)s->blk_id, p->tc.flw);
   /* the next Present waits for 3, not made yet: released once it is made */
   const uint64_t k5 = call7(p, 5, false, t += MS);
   CHECK(s->blk_id == 3 && p->tc.rel_pw == 1 && !s->hb_from, "5a: waits for 3 not made: blk %llu, releases %u",
         (unsigned long long)s->blk_id, p->tc.rel_pw);
   made7(p, k3, t += 2 * MS);
   CHECK(p->tc.rel_pw == 2 && p->rel_to == k3 + 1 && s->hb_from == t, "5a: 3 made: releases %u, released to %llu",
         p->tc.rel_pw, (unsigned long long)p->rel_to);
   out7(p, t += 50000);
   /* a present while 3 is unfinished: the Present did not wait for it (the frame latency is 4) */
   call7(p, 6, false, t += MS);
   CHECK(p->tc.rel_extra == 1 && s->lat == 4 && s->blk_id == 3 && !s->hb_from && p->tc.rel_pw == 2,
         "5a: not needed %u, frame latency %u, blk %llu", p->tc.rel_extra, s->lat, (unsigned long long)s->blk_id);
   done7(p, 3, t += MS);
   call7(p, 7, false, t += MS);   /* U 4 (4, 5, 6, 7): waits for 4, not made */
   CHECK(s->blk_id == 4 && p->tc.rel_pw == 2 && p->tc.rel_extra == 1, "5a: frame latency 4 now: blk %llu",
         (unsigned long long)s->blk_id);
   printf("test_pace_rule: release at the frame latency: %u releases of %u images, %u not needed, frame latency %u; "
          "held back %.2f ms\n", p->tc.rel_pw, p->tc.rel_img, p->tc.rel_extra, s->lat, p->tc.blk);
   (void)k5;
   free(p);
   /* 5b: the same with XMX_LAYER_PACE_RELEASE=0 and with the default (1: at an acquire only): the release that would
    * have been, the hold to its time */
   for (int rm = 0; rm <= 1; rm++) {
      p = make7(3, rm);
      s = &p->sws[0];
      t = 1000 * MS;
      call7(p, 1, true, t);
      out7(p, t += MS);
      done7(p, 1, t);
      call7(p, 2, true, t += MS);
      call7(p, 3, false, t += MS);
      call7(p, 4, false, t += MS);
      CHECK(p->tc.due_pw == 1 && !p->tc.rel_pw && !p->rel_to && s->hb_from,
            "5b, release %d: due %u, releases %u, released to %llu", rm, p->tc.due_pw, p->tc.rel_pw,
            (unsigned long long)p->rel_to);
      out7(p, t += 3 * MS);
      CHECK(p->tc.blk > 2.99 && p->tc.blk < 3.01, "5b, release %d: held back %.2f ms (3)", rm, p->tc.blk);
      free(p);
   }
   /* 5c: ids without present waits: nothing (the ring full: the oldest drop out); a wait later starts it */
   p = make7(3, 2);
   s = &p->sws[0];
   t = 1000 * MS;
   for (uint64_t id = 1; id <= 40; id++)
      call7(p, id, true, t += MS);
   CHECK(!s->waits && s->npid == NPID && !p->tc.rel_pw && !s->blk_id && !p->rel_to, "5c: no waits: %u unfinished, "
         "releases %u", s->npid, p->tc.rel_pw);
   done7(p, 40, t += MS);
   CHECK(s->waits == 1 && !s->npid, "5c: wait for 40: waits %u, %u unfinished", s->waits, s->npid);
   free(p);
   /* 5d: the floor 2 (VKD3D_SWAPCHAIN_LATENCY_FRAMES=2): U 2 is the frame latency */
   p = make7(2, 2);
   s = &p->sws[0];
   t = 1000 * MS;
   call7(p, 1, true, t);
   out7(p, t += MS);
   done7(p, 1, t);
   const uint64_t d2 = call7(p, 2, true, t += MS);
   call7(p, 3, false, t += MS);
   CHECK(s->blk_id == 2 && p->tc.rel_pw == 1 && p->rel_to == d2 + 1, "5d: floor 2: blk %llu, releases %u",
         (unsigned long long)s->blk_id, p->tc.rel_pw);
   free(p);
   /* 5e: an acquire waits while the layer holds a made image: released (the default, XMX_LAYER_PACE_RELEASE=1); the
    * wait held back until it is out */
   p = make7(3, 1);
   s = &p->sws[0];
   t = 1000 * MS;
   const uint64_t a1 = call7(p, 1, true, t);
   call7(p, 2, false, t += MS);
   pthread_mutex_lock(&p->m);
   s->acq_wait = true;
   want_now(p, &p->jobs[a1 % NJOB], t += MS);
   pthread_mutex_unlock(&p->m);
   CHECK(p->tc.rel_acq == 1 && p->rel_to == a1 + 1 && s->acq_from == t, "5e: acquire: releases %u, released to %llu",
         p->tc.rel_acq, (unsigned long long)p->rel_to);
   out7(p, t += 200000);
   CHECK(!s->acq_from && p->tc.acq > 0.199 && p->tc.acq < 0.201, "5e: acquire held back %.3f ms (0.2)", p->tc.acq);
   free(p);
   /* 5f: a release presents up to the last made image, in order; the rule off and no hold: nothing held */
   p = make7(3, 1);
   t = 1000 * MS;
   call7(p, 1, true, t);
   call7(p, 2, false, t);
   const uint64_t f3 = call7(p, 3, true, t);
   call7(p, 4, false, t);
   pthread_mutex_lock(&p->m);
   const unsigned nrel = release_now(p, &p->sws[0], false);
   const unsigned nrel2 = release_now(p, &p->sws[0], false);
   p->active = false;
   pthread_mutex_unlock(&p->m);
   const uint64_t f5 = call7(p, 5, true, t);
   pthread_mutex_lock(&p->m);
   const bool held_off = job_held(p, f5 + 1);
   p->holding = true;   /* the presenter still in its wait: what it holds is held */
   const bool held_hold = job_held(p, f5 + 1);
   pthread_mutex_unlock(&p->m);
   CHECK(nrel == 3 && !nrel2 && p->rel_to == f3 + 1 && !held_off && held_hold,
         "5f: released %u (again %u) to %llu; held with the rule off %d, in a hold %d", nrel, nrel2,
         (unsigned long long)p->rel_to, held_off, held_hold);
   free(p);
   /* 5g: an acquire waits while the layer holds two made images: the default releases the oldest only (the second
    * stays and is paced); XMX_LAYER_PACE_RELEASE_ALL=1 both, in order */
   for (int one = 1; one >= 0; one--) {
      p = make7(3, 1);
      p->release_one = one;
      s = &p->sws[0];
      t = 1000 * MS;
      const uint64_t g1 = call7(p, 1, true, t);
      const uint64_t g2 = call7(p, 2, true, t += MS);
      call7(p, 3, false, t += MS);
      pthread_mutex_lock(&p->m);
      s->acq_wait = true;
      want_now(p, &p->jobs[g1 % NJOB], t += MS);
      pthread_mutex_unlock(&p->m);
      CHECK(p->tc.rel_acq == 1 && p->tc.rel_img == (one ? 1u : 2u) && p->rel_to == (one ? g1 : g2) + 1,
            "5g, the oldest only %d: releases %u of %u images, released to %llu", one, p->tc.rel_acq, p->tc.rel_img,
            (unsigned long long)p->rel_to);
      free(p);
   }
   /* 5h: no present call for 5 s: one stall line with what waits where; none before 5 s, none twice */
   p = make7(3, 1);
   FILE *keep = p->log;
   p->log = tmpfile();
   CHECK(p->log != NULL, "5h: no temporary file");
   if (p->log) {
      t = 1000 * MS;
      call7(p, 1, true, t);
      __atomic_store_n(&p->last_call, t, __ATOMIC_RELAXED);
      __atomic_store_n(&p->in_acq, 1, __ATOMIC_RELAXED);
      p->sws[0].n = 3;
      pthread_mutex_lock(&p->m);
      stall_check(p, t + 4900 * MS);
      const long early = ftell(p->log);
      stall_check(p, t + 5100 * MS);
      stall_check(p, t + 9000 * MS);
      pthread_mutex_unlock(&p->m);
      char sl[4096];
      rewind(p->log);
      const size_t got = fread(sl, 1, sizeof(sl) - 1, p->log);
      sl[got] = 0;
      int lines = 0;
      for (const char *x = sl; (x = strstr(x, "stall:")) != NULL; x++)
         lines++;
      CHECK(early == 0 && lines == 1 && strstr(sl, "no present call for 5.1 s") && strstr(sl, "queued 1,") &&
            strstr(sl, ": 1 acquire,") && strstr(sl, "swap chain 0x77: 3 images, 1 queued"),
            "5h: %d stall lines (%ld bytes before 5 s): %.400s", lines, early, sl);
      const char *st = strstr(sl, "stall:");
      printf("test_pace_rule: stall line: %.*s\n", st ? (int)strcspn(st, "\n") : 6, st ? st : "(none)");
      fclose(p->log);
   }
   p->log = keep;
   free(p);

   /* 6a: fdinfo as xe and i915 print it */
   uint64_t gid;
   unsigned gn;
   struct gcls gc[GPU_CLS];
   const bool xe = gpu_parse("drm-driver:\txe\ndrm-client-id:\t3228\ndrm-cycles-rcs:\t366230976\n"
                             "drm-total-cycles-rcs:\t1033401112055\ndrm-cycles-bcs:\t5226478\n"
                             "drm-total-cycles-bcs:\t1033401112055\ndrm-cycles-ccs:\t47995287\n"
                             "drm-total-cycles-ccs:\t1033401112055\ndrm-engine-capacity-ccs:\t2", &gid, gc, &gn);
   CHECK(xe && gid == 3228 && gn == 2 && !strcmp(gc[0].name, "rcs") && gc[0].busy == 366230976ull &&
         gc[0].total == 1033401112055ull && !strcmp(gc[1].name, "ccs") && gc[1].cap == 2,
         "6a: xe: %d, id %llu, %u classes", xe, (unsigned long long)gid, gn);
   const bool i915 = gpu_parse("drm-driver:\ti915\ndrm-client-id:\t7\ndrm-engine-render:\t123456 ns\n"
                               "drm-engine-copy:\t5 ns\ndrm-engine-compute:\t99 ns\ndrm-engine-capacity-compute:\t4\n",
                               &gid, gc, &gn);
   CHECK(i915 && gid == 7 && gn == 2 && !strcmp(gc[0].name, "render") && gc[0].busy == 123456 && !gc[0].total &&
         !strcmp(gc[1].name, "compute") && gc[1].cap == 4, "6a: i915: %d, %u classes", i915, gn);
   CHECK(!gpu_parse("pos:\t0\nflags:\t0100002\nmnt_id:\t15\n", &gid, gc, &gn) && !gpu_parse("", &gid, gc, &gn),
         "6a: a file of another kind");
   /* 6b: the clients of made-up files: 3 and 4 one xe client, 5 no DRM file, 6 an i915 client, 7 one without engine
    * figures, 8 without fdinfo */
   snprintf(groot, sizeof(groot), "/tmp/test_pace_rule-XXXXXX");
   CHECK(mkdtemp(groot) != NULL, "6b: a folder");
   char sub[300];
   snprintf(sub, sizeof(sub), "%s/fd", groot);
   mkdir(sub, 0700);
   snprintf(sub, sizeof(sub), "%s/fdinfo", groot);
   mkdir(sub, 0700);
   glink("3", "/dev/dri/renderD128");
   glink("4", "/dev/dri/renderD128");
   glink("5", "/dev/null");
   glink("6", "/dev/dri/card1");
   glink("7", "/dev/dri/renderD129");
   glink("8", "/dev/dri/renderD130");
   gxe("fdinfo/3", 3228, 1000, 0, 1000000);
   gxe("fdinfo/4", 3228, 1000, 0, 1000000);
   gi915("fdinfo/6", 7, 0);
   gfile("fdinfo/7", "drm-driver:\txe\ndrm-client-id:\t99\ndrm-total-system0:\t4 KiB\n");
   gpu_root = groot;
   struct gpu g8;
   memset(&g8, 0, sizeof(g8));
   gpu_scan(&g8);
   int f6 = 0, f34 = 0;
   for (unsigned i = 0; i < g8.nfd; i++)
      f6 += g8.fd[i] == 6, f34 += g8.fd[i] == 3 || g8.fd[i] == 4;
   CHECK(g8.nfd == 2 && f6 == 1 && f34 == 1, "6b: %u clients found", g8.nfd);
   struct gsample sa, sb;
   CHECK(gpu_sample(&g8, &sa) && sa.n == 3, "6b: a sample, %u classes", sa.n);
   sa.t = 1000 * MS;
   gxe("fdinfo/3", 3228, 1000 + 9600000, 1920000, 1000000 + 19200000);
   gxe("fdinfo/4", 3228, 1000 + 9600000, 1920000, 1000000 + 19200000);
   gi915("fdinfo/6", 7, 1000000);
   CHECK(gpu_sample(&g8, &sb), "6b: the second sample");
   sb.t = sa.t + 4 * MS;
   /* xe rcs 9.6 of 19.2 M cycles (0.5), ccs 1.92 M of 19.2 M on 2 engines (0.05), i915 render 1 ms of 4 (0.25) */
   const double busy = gpu_busy(&sa, &sb);
   CHECK(busy > 0.7999 && busy < 0.8001, "6b: busy %.4f (0.8)", busy);
   char path8[600];
   snprintf(path8, sizeof(path8), "%s/fdinfo/6", groot);
   remove(path8);
   struct gsample sc8;
   const bool gone = gpu_sample(&g8, &sc8);
   gpu_scan(&g8);
   const bool one = g8.nfd == 1 && gpu_sample(&g8, &sc8);
   sc8.t = sb.t + 4 * MS;
   CHECK(!gone && one && gpu_busy(&sb, &sc8) < 0, "6b: a client gone: no figures across it (%d, %d)", gone, one);
   /* 6c: the idle time while held back: 10 ms held back between samples 20 ms apart, busy 0.25: 7.5 ms idle; then a
    * hold running at the next sample, busy 1: 5 ms more held back, none idle */
   struct gpu ga;
   memset(&ga, 0, sizeof(ga));
   struct gsample s0 = { .t = 1000 * MS, .sig = 1, .n = 1 }, s1, s2;
   strcpy(s0.c[0].name, "rcs");
   s0.c[0].total = 1000;
   s1 = s0, s2 = s0;
   s1.t += 20 * MS, s1.c[0].busy = 250, s1.c[0].total = 2000;
   s2.t = s1.t + 10 * MS, s2.c[0].busy = 1250, s2.c[0].total = 3000;
   gpu_account(&ga, &s0);
   ga.hb_int = 10 * MS;
   gpu_account(&ga, &s1);
   const struct gtot ta = ga.tot;
   ga.hb_n = 1;
   ga.hb_since = s1.t + 5 * MS;
   gpu_account(&ga, &s2);
   CHECK(ta.held == 10 * MS && ta.idle == 7500000 && ta.busy == 5 * MS && ta.span == 20 * MS &&
         ga.tot.held == 15 * MS && ga.tot.idle == 7500000 && ga.tot.span == 30 * MS && ga.tot.busy == 15 * MS,
         "6c: held %llu idle %llu busy %llu span %llu, then held %llu idle %llu", (unsigned long long)ta.held,
         (unsigned long long)ta.idle, (unsigned long long)ta.busy, (unsigned long long)ta.span,
         (unsigned long long)ga.tot.held, (unsigned long long)ga.tot.idle);
   /* 6d: the sampler thread on the files: a 10 ms hold, read at its start and end */
   gi915("fdinfo/6", 7, 1000000);
   p = make(0);
   struct gpu *gt = &p->gpu;
   pthread_condattr_t ca8;
   pthread_condattr_init(&ca8);
   pthread_condattr_setclock(&ca8, CLOCK_MONOTONIC);
   pthread_mutex_init(&gt->m, NULL);
   pthread_cond_init(&gt->cv, &ca8);
   pthread_condattr_destroy(&ca8);
   gpu_scan(gt);
   gt->scanned = now_ns();
   gt->on = true;
   pthread_create(&gt->th, NULL, gpu_main, gt);
   sleep_until(now_ns() + 5 * MS);
   hb_mark(p, true, now_ns());
   sleep_until(now_ns() + 10 * MS);
   hb_mark(p, false, now_ns());
   sleep_until(now_ns() + 20 * MS);
   pthread_mutex_lock(&gt->m);
   gt->quit = true;
   pthread_cond_signal(&gt->cv);
   pthread_mutex_unlock(&gt->m);
   pthread_join(gt->th, NULL);
   char gtext[192];
   const struct gtot zero = { 0 };
   gpu_text(p, &zero, &gt->tot, 1.0, gtext, sizeof(gtext));
   printf("test_pace_rule: the GPU sampler on made-up files: %llu reads, held back %.1f ms, %s\n",
          (unsigned long long)gt->tot.reads, gt->tot.held / 1e6, gtext);
   CHECK(gt->tot.reads >= 3 && gt->tot.held >= 9 * MS && gt->tot.held <= 40 * MS && gt->tot.idle == gt->tot.held,
         "6d: %llu reads, held %llu, idle %llu", (unsigned long long)gt->tot.reads, (unsigned long long)gt->tot.held,
         (unsigned long long)gt->tot.idle);
   pthread_cond_destroy(&gt->cv);
   pthread_mutex_destroy(&gt->m);
   free(p);
   gpu_root = "/proc/self";
   static const char *const gnames[] = { "fd/3", "fd/4", "fd/5", "fd/6", "fd/7", "fd/8", "fdinfo/3", "fdinfo/4",
                                         "fdinfo/6", "fdinfo/7", "fdinfo", "fd" };
   for (unsigned i = 0; i < sizeof(gnames) / sizeof(gnames[0]); i++) {
      snprintf(path8, sizeof(path8), "%s/%s", groot, gnames[i]);
      remove(path8);
   }
   remove(groot);
   /* 7a: 7 ms between images at 2x, 3x and 4x; then one gap of 150 ms; then 6 ms, then 8 */
   for (unsigned x = 2; x <= 4; x++) {
      struct seen w, g, f;
      p = make(0);
      t = fg_frames(p, 1000 * MS, 30, x, x * 7 * MS, &w);
      t = fg_frames(p, t, 60, x, x * 7 * MS, &w);
      CHECK(p->active && w.lo > 6.999 && w.hi < 7.001 && !w.cuts, "7a, %ux: %.3f to %.3f ms between images (7), %u "
            "holds cut", x, w.lo, w.hi, w.cuts);
      t = fg_frames(p, t + 150 * MS, 60, x, x * 7 * MS, &g);
      CHECK(p->active && g.lo > 6.999 && g.hi < 7.001 && g.hold < w.hold + 0.001 && !g.cuts,
            "7a, %ux, after a gap of 150 ms: %.3f to %.3f ms between images (7), longest hold %.2f ms (%.2f before), "
            "%u holds cut", x, g.lo, g.hi, g.hold, w.hold, g.cuts);
      t = fg_frames(p, t, 12 / x + 1, x, x * 6 * MS, &f);
      const double fast = p->T;
      t = fg_frames(p, t, 30 / x + 1, x, x * 8 * MS, &f);
      const double slow = p->T;
      CHECK(fast > 5.999 && fast < 6.001 && slow > 7.999 && slow < 8.001,
            "7a, %ux: %.3f ms between images after a change to 6 ms, %.3f after one to 8", x, fast, slow);
      printf("test_pace_rule: %ux, a frame's images at once: %.2f ms between images, longest hold %.2f ms; after a gap "
             "of 150 ms %.2f to %.2f ms, longest hold %.2f ms\n", x, w.hi, w.hold, g.lo, g.hi, g.hold);
      free(p);
   }
   /* 7b: even images, 7 ms apart, a gap of 1.6 s every 100 images; the same as calls */
   p = make(0);
   struct xpace *c = make(0);
   c->armed = false;
   unsigned on = 0, armed = 0;
   t = 1000 * MS;
   for (i = 0; i < 1000; i++) {
      t += i % 100 == 99 ? 1600 * MS : 7 * MS;
      feed(p, t);
      on += p->active;
      armed += arm(c, t);
   }
   printf("test_pace_rule: even images with gaps of 1.6 s: %u of 1000 paced, %u calls deferred\n", on, armed);
   CHECK(!on && !armed, "7b: even images taken for frame generation's: %u paced, %u calls deferred", on, armed);
   free(p);
   free(c);
   /* 8 */
   for (unsigned x = 2; x <= 4; x++) {
      const double hitch = back_after(x, x * 7 * MS, 400 / (x * 7), 1), half = back_after(x, x * 7 * MS, 2, 500 / (x * 14));
      printf("test_pace_rule: %ux, a game that waits for held images: back at its rate %.0f ms after a frame of 400 ms, "
             "%.0f ms after half a second at half the rate\n", x, hitch, half);
      CHECK(hitch >= 0 && hitch < 500 && half >= 0 && half < 500, "8, %ux: back after %.0f and %.0f ms", x, hitch, half);
   }
   /* 9 */
   {
      char name[] = "/tmp/test_pace_rule-XXXXXX";
      struct limit l = { .fd = mkstemp(name), .refresh = 6944444 };
      uint32_t on = 1;
      t = 1000 * MS;
      l.refresh_at = t;   /* the display's rate as if just read */
      CHECK(l.fd >= 0 && pwrite(l.fd, &on, sizeof(on), 0) == sizeof(on) && limit_floor(&l, t) == 6909280,
            "9: the limit on: %.4f ms", l.floor / 1e6);
      on = 0;
      CHECK(pwrite(l.fd, &on, sizeof(on), 0) == sizeof(on) && limit_floor(&l, t + 100 * MS) == 6909280 &&
            limit_floor(&l, t + 300 * MS) == 0, "9: the limit off: %.4f ms", l.floor / 1e6);
      close(l.fd);
      remove(name);
      p = make(0);
      p->floor = 6909280;
      uint64_t out = t;
      for (i = 0; i < 1000; i++) {
         /* made as soon as the one before is out; the wake-up up to 0.9 ms late */
         const uint64_t slot = limit_slot(p, out + 10000);
         out = (slot > out + 10000 ? slot : out + 10000) + i % 10 * 100000ull;
      }
      const double each = (double)(out - t) / 1000 / 1e6;
      CHECK(each > 6.90 && each < 6.92, "9: faster images go out every %.3f ms (6.909)", each);
      unsigned waits = 0;
      for (i = 0; i < 1000; i++) {
         out += 7500000;
         waits += limit_slot(p, out) > out;
      }
      CHECK(!waits, "9: %u of 1000 slower images wait", waits);
      printf("test_pace_rule: SteamOS's frame limit at 144 Hz: faster images every %.3f ms, %u of 1000 slower ones wait\n",
             each, waits);
      free(p);
   }
   printf("test_pace_rule: %s\n", fails ? "FAILED" : "ok");
   return fails ? 1 : 0;
}
