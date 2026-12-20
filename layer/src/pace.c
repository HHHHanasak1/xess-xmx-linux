/* pace.c - XMX_LAYER_PACE: frame generation's images at even intervals, at vkQueuePresentKHR.
 *
 * Frame generation hands the images of a rendered frame over almost together, and a display that shows the newest
 * image at each refresh shows some of them for one refresh, or not at all. With XeSS-FG under vkd3d-proton the
 * presents are made on vkd3d's queue thread soon after the game's Present, long before the GPU has made the images.
 * A wait inside vkQueuePresentKHR cannot space them: the call comes before the image is ready, and vkd3d's queue
 * thread (which also submits the game's next frame, under its lock of the VkQueue) would be held up.
 *
 * So with XMX_LAYER_PACE=1, once the presents come in a row the way frame generation's do (until then, and again
 * when they have not for 5 s, they pass through on the caller's thread as without the layer: a game without frame
 * generation, a menu, a loading screen), vkQueuePresentKHR returns at once and the present happens later on the
 * layer's thread:
 *  - on the caller's thread: one submission waits for the present's semaphores and signals the layer's semaphore and
 *    fence of that swap chain image; the present (image, present ids, present fence, present mode, present
 *    timing) is queued;
 *  - the watcher thread waits for the fences in order: the time each image became ready (GPU done);
 *  - the presenter thread presents them in order. While at least a fifth of the last 48 images became ready right
 *    behind another one (less than 0.4 of the mean time between images), an image goes out at
 *    max(ready, previous present + K * that mean), whatever its place in a rendered frame: frame generation's
 *    images come out at their own mean rate. Holds are bounded (four mean times + 2 ms, 60 ms). Otherwise each
 *    image is presented as soon as it is dequeued (no wait for the GPU).
 *    The rule comes on after 8 such checks in a row (one per image) and goes off after 24 without. Where pacing
 *    itself evens out when the images become ready (the game waits for the images the layer holds), that turned it
 *    off and on again every second or two (Forza Horizon 6 with FSR_FG=inject: 24 times in 60 s; Wuthering Waves
 *    under SteamOS's frame limit: 8 times in 60 s, with longer holds). So once it has come on again within 5 s of
 *    going off, it goes off only after that long without images in a row: 1 s, then 4, 16 and 60 s, until the
 *    presents pass through again (5 s off).
 * The rule needs no image count and no steady pattern inside a frame. A game's own XeSS-FG at 4x has none: it
 * presents the rendered frame only a fourth of a frame after the GPU finished the first generated image, which is
 * right before the next frame's first Present, and with a Vulkan queue for each D3D12 queue
 * (ANV_QUEUE_OVERRIDE=gc=4) the second and third generated image get the GPU a time slice after the first.
 * Wuthering Waves 4x, Arc B390, 2026-12-16, ms after the game's Present returned: generated 1 ready 20.7,
 * generated 2 26.2, generated 3 26.5, the rendered frame 32.3, the next frame 28.7 ms later. Unpaced, the display
 * showed three images of four (the second generated one is replaced 0.3 ms after it came); paced, all four, 7.1 ms
 * apart, the rendered frame 7.6 ms later than without (43.0 against 35.4 ms; with SteamOS's frame limit, which
 * also shows all four, 52.8 ms).
 * What it costs is that time: the rendered frame is the last image of its frame, and at even intervals it goes
 * out (n - 1) / n of a frame after the first generated image, which cannot go out before it is ready. A game's own
 * XeSS-FG does not see the hold (its frame rate and the shim's latency figure are the same with and without,
 * measured within one launch). XMX_LAYER_PACE_K below 1 gives some of it back for intervals that are less even.
 * The VkQueue and the swap chain are then used by two threads: the layer serialises its own present with every
 * queue command (vkQueueSubmit*, vkQueueBindSparse, vkQueueWaitIdle, vkDeviceWaitIdle) and swap chain command
 * (acquire, HDR metadata, release, destroy) passing through it. While presents are deferred, an acquire waits in
 * steps of 0.5 ms so that it never holds the swap chain for longer while the presenter needs it.
 * XMX_LAYER_PACE=log: the same submission and fences from the first present on, the present stays on the caller's
 * thread (measuring only).
 * Pacing holds images: the swap chain gets XMX_LAYER_PACE_IMAGES (default 2) more than asked for.
 * XMX_LAYER_PACE_K (default 0.97), XMX_LAYER_PACE_LOG=<file>, XMX_LAYER_PACE_TRACE=1: one line per present
 * (P: deferred, T: passed through, C and R with =log: called and ready).
 * XMX_LAYER_PACE_AB=<seconds>: pacing is allowed and held off in turn, that long each, and the log says how many
 * images a second became ready in each stretch ("ab: ..."): what pacing costs in frame rate, read off one launch. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "pace.h"

#define MAXQ 16
#define MAXSW 8
#define MAXIMG 16
#define NJOB 64
#define NHIST 48
#define MS 1000000ull

#define PACE_FNS(X) \
   X(QueueSubmit) X(QueueSubmit2) X(QueueSubmit2KHR) X(QueueBindSparse) X(QueueWaitIdle) X(DeviceWaitIdle) \
   X(QueuePresentKHR) X(AcquireNextImageKHR) X(AcquireNextImage2KHR) X(CreateSwapchainKHR) X(DestroySwapchainKHR) \
   X(GetSwapchainImagesKHR) X(SetHdrMetadataEXT) X(ReleaseSwapchainImagesKHR) X(ReleaseSwapchainImagesEXT) \
   X(CreateSemaphore) X(DestroySemaphore) X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences)

struct pq {
   VkQueue h;
   pthread_mutex_t m;
};

struct psw {
   VkSwapchainKHR h;            /* 0: free */
   pthread_mutex_t m;
   uint32_t n;
   VkSemaphore sem[MAXIMG];     /* signalled by the layer's submission, waited by the present */
   VkFence fence[MAXIMG];
   bool busy[MAXIMG];           /* fence submitted, the watcher has not seen it signalled yet */
   VkResult sticky;             /* a deferred present failed: presents pass through until the swap chain is gone */
   int pending;                 /* queued presents not presented yet */
   int want;                    /* the presenter waits for m: a polling acquire steps aside (mutexes are not fair) */
};

struct pjob {
   struct psw *s;
   struct pq *q;                /* its lock (NULL beyond MAXQ queues) */
   VkQueue qh;
   uint32_t idx;
   bool has_id, has_id2, has_pfence, has_mode, has_timing;
   uint64_t id, id2;
   VkPresentTimingInfoEXT timing;
   VkFence pfence;
   VkPresentModeKHR mode;
   uint64_t call, ready;        /* ns: vkQueuePresentKHR called, image ready (GPU done) */
   bool watched, nowait;        /* nowait: no fence (the watcher skips it) */
};

struct xpace {
   uint64_t key;
   VkDevice dev;
   int mode;                    /* 1 pace, 2 log */
#define X(n) PFN_vk##n n;
   PACE_FNS(X)
#undef X
   pthread_mutex_t m;           /* everything below */
   pthread_cond_t cv;
   struct pq qs[MAXQ];
   int nq;
   struct psw sws[MAXSW];
   struct pjob jobs[NJOB];
   uint64_t tail, watch, head;  /* enqueued, watched, presented */
   pthread_t watcher, presenter;
   bool threads, quit;
   /* the ready times and what they show */
   uint64_t hist[NHIST];
   unsigned nhist, hpos;
   double T;                    /* ms: the mean time between the last images */
   int good, inrow;             /* checks in a row with images in a row; how many of the last ones were */
   bool active;
   bool armed;                  /* the presents are deferred; false: they pass through and only their calls count */
   uint64_t chist[NHIST];       /* not armed: when the last presents were called */
   unsigned nchist, chpos;
   int cgood;                   /* ... and the checks in a row that found calls in a row */
   uint64_t idle_since;         /* armed: since when the rule has been off (0: it is on) */
   uint64_t last_out;
   double K;
   uint64_t ab_ns, ab_from;     /* XMX_LAYER_PACE_AB: the length of a stretch, the start of this one */
   bool ab_off;                 /* ... and whether pacing is held off in it */
   unsigned ab_n;               /* ... and the images that became ready in it */
   int bad;                     /* checks in a row that found no images in a row */
   uint64_t bad_from;           /* ... since when (the ready time of the first of them; 0: the last check found some) */
   uint64_t off_at;             /* when the rule went off by itself (0: it is on, or came on again since) */
   uint64_t off_hold;           /* ns: how long it must find none in a row before it goes off (0: the 24 checks) */
   unsigned flaps;              /* times it came on again within 5 s of going off, since the presents were deferred */
   int extra_images;            /* XMX_LAYER_PACE_IMAGES: swap chain images added (default 2) */
   /* log */
   FILE *log;
   bool trace;
   uint64_t t0, logt;
   unsigned l_pres, l_active, l_held, l_cut;
   double l_hold, l_hold_max, l_late_max, l_call_max, l_lockw_max, l_acq, l_acq_max, l_lat, l_sub_max;
};

static struct xpace *paces[4];
static pthread_mutex_t paces_m = PTHREAD_MUTEX_INITIALIZER;

static uint64_t
now_ns(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void
sleep_until(uint64_t t)
{
   struct timespec ts = { .tv_sec = (time_t)(t / 1000000000ull), .tv_nsec = (long)(t % 1000000000ull) };
   while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR)
      ;
}

static void
abs_ts(struct timespec *ts, uint64_t t)
{
   /* pthread_cond_timedwait: CLOCK_MONOTONIC (the condition variable is made so) */
   ts->tv_sec = (time_t)(t / 1000000000ull);
   ts->tv_nsec = (long)(t % 1000000000ull);
}

static void __attribute__((format(printf, 2, 3)))
plog(struct xpace *p, const char *fmt, ...)
{
   if (!p->log)
      return;
   va_list ap;
   va_start(ap, fmt);
   fprintf(p->log, "%9.3f ", (now_ns() - p->t0) / 1e6);
   vfprintf(p->log, fmt, ap);
   fputc('\n', p->log);
   va_end(ap);
}

static struct xpace *
pace_of(void *dispatchable)
{
   const uint64_t k = (uint64_t)(uintptr_t)(*(void **)dispatchable);
   for (int i = 0; i < 4; i++)
      if (paces[i] && paces[i]->key == k)
         return paces[i];
   return NULL;
}

static struct pq *
pq_of(struct xpace *p, VkQueue q)
{
   for (int i = 0; i < p->nq; i++)
      if (p->qs[i].h == q)
         return &p->qs[i];
   pthread_mutex_lock(&p->m);
   struct pq *r = NULL;
   for (int i = 0; i < p->nq; i++)
      if (p->qs[i].h == q)
         r = &p->qs[i];
   if (!r && p->nq < MAXQ) {
      r = &p->qs[p->nq];
      pthread_mutex_init(&r->m, NULL);
      r->h = q;
      __atomic_store_n(&p->nq, p->nq + 1, __ATOMIC_RELEASE);
   }
   pthread_mutex_unlock(&p->m);
   return r;   /* NULL only beyond MAXQ queues: then that queue is not serialised (never seen) */
}

static struct psw *
psw_of(struct xpace *p, VkSwapchainKHR h)
{
   if (!h)
      return NULL;
   for (int i = 0; i < MAXSW; i++)
      if (p->sws[i].h == h)
         return &p->sws[i];
   return NULL;
}

#define QLOCK(q) do { if (q) pthread_mutex_lock(&(q)->m); } while (0)
#define QUNLOCK(q) do { if (q) pthread_mutex_unlock(&(q)->m); } while (0)

/* waits until no present of s (all swap chains: NULL) is queued */
static void
flush(struct xpace *p, struct psw *s)
{
   pthread_mutex_lock(&p->m);
   while (!p->quit && (s ? s->pending > 0 : p->head < p->tail))
      pthread_cond_wait(&p->cv, &p->m);
   pthread_mutex_unlock(&p->m);
}

/* ---- what the ready times show: images in a row ---- */
static void classify_rule(struct xpace *p);

/* armed -> not armed: the rule has been off for 5 s (a menu, frame generation turned off). Presents that are queued
 * still go out in their order; the next ones wait for them and then pass through (present_through). */
static void
classify(struct xpace *p)
{
   classify_rule(p);
   if (p->mode != 1 || !p->armed || p->ab_ns)
      return;
   const uint64_t now = p->hist[(p->hpos + NHIST - 1) % NHIST];
   if (p->active)
      p->idle_since = 0;
   else if (!p->idle_since)
      p->idle_since = now;
   else if (now - p->idle_since >= 5000 * MS) {
      __atomic_store_n(&p->armed, false, __ATOMIC_RELEASE);
      p->nchist = p->chpos = 0;
      p->cgood = 0;
      p->idle_since = 0;
      plog(p, "no images in a row for 5 s: the presents pass through again");
   }
}

static void
classify_rule(struct xpace *p)
{
   if (p->nhist < NHIST) {
      p->active = false;
      return;
   }
   uint64_t r[NHIST];
   for (unsigned i = 0; i < NHIST; i++)
      r[i] = p->hist[(p->hpos + i) % NHIST];
   if (p->ab_ns) {
      const uint64_t now = r[NHIST - 1];
      if (!p->ab_from)
         p->ab_from = now;
      p->ab_n++;
      if (now - p->ab_from >= p->ab_ns) {
         plog(p, "ab: pacing %s for %.1f s: %.2f images/s, %u images%s", p->ab_off ? "held off" : "allowed",
              (now - p->ab_from) / 1e9, p->ab_n / ((now - p->ab_from) / 1e9), p->ab_n,
              p->ab_off || p->active ? "" : " (it was not on at the end)");
         p->ab_off = !p->ab_off;
         p->ab_from = now;
         p->ab_n = 0;
      }
   }
   const double avg = (double)(r[NHIST - 1] - r[0]) / (NHIST - 1) / 1e6;
   int tiny = 0;
   for (unsigned i = 1; i < NHIST; i++)
      tiny += (double)(r[i] - r[i - 1]) / 1e6 < 0.4 * avg;
   const bool ok = avg >= 2.0 && avg <= 50.0 && tiny * 5 >= (int)(NHIST - 1);
   p->T = avg;
   p->inrow = tiny;
   p->good = ok ? p->good + 1 : 0;
   p->bad = ok ? 0 : p->bad + 1;
   const uint64_t now = r[NHIST - 1];
   p->bad_from = ok ? 0 : p->bad_from ? p->bad_from : now;
   const bool was = p->active;
   /* on after 8 checks; off after 24, and after off_hold without images in a row */
   p->active = p->mode == 1 && !p->ab_off &&
               (p->active ? p->bad < 24 || now - p->bad_from < p->off_hold : p->good >= 8);
   if (was && !p->active && !p->ab_off)
      p->off_at = now;   /* the rule's own off; an A/B stretch that holds pacing off is not one */
   char why[112] = "";
   if (!was && p->active && p->off_at && now - p->off_at < 5000 * MS) {
      /* back within 5 s: the hold grows (1, 4, 16, 60 s) */
      p->flaps++;
      p->off_hold = p->off_hold ? p->off_hold * 4 : 1000 * MS;
      if (p->off_hold > 60000 * MS)
         p->off_hold = 60000 * MS;
      snprintf(why, sizeof(why), "; on again %.2f s after it went off (%u): off from now on after %.0f s without",
               (now - p->off_at) / 1e9, p->flaps, p->off_hold / 1e9);
   }
   if (!was && p->active)
      p->off_at = 0;
   if (was != p->active)
      plog(p, "pacing %s: %.2f ms between images on average, %d of the last %d right behind another%s",
           p->active ? "ON" : "off", avg, tiny, NHIST - 1, why);
}

/* ---- the watcher: the ready time of every image ---- */
static void *
watcher_main(void *arg)
{
   struct xpace *p = arg;
   pthread_mutex_lock(&p->m);
   for (;;) {
      while (!p->quit && p->watch == p->tail)
         pthread_cond_wait(&p->cv, &p->m);
      if (p->quit)
         break;
      struct pjob *j = &p->jobs[p->watch % NJOB];
      if (j->nowait) {
         j->watched = true;
         p->watch++;
         pthread_cond_broadcast(&p->cv);
         continue;
      }
      VkFence f = j->s->fence[j->idx];
      pthread_mutex_unlock(&p->m);
      VkResult r = p->WaitForFences(p->dev, 1, &f, VK_TRUE, 2000 * MS);
      const uint64_t t = now_ns();
      if (r == VK_SUCCESS)
         p->ResetFences(p->dev, 1, &f);
      pthread_mutex_lock(&p->m);
      if (r != VK_SUCCESS)
         plog(p, "fence wait failed: %d", r);
      j->ready = t;
      j->watched = true;
      j->s->busy[j->idx] = r != VK_SUCCESS;   /* a fence that never signalled is not used again */
      if (p->trace && p->mode == 2)
         plog(p, "R %u ready %.3f", j->idx, (t - p->t0) / 1e6);
      p->hist[p->hpos] = t;
      p->hpos = (p->hpos + 1) % NHIST;
      if (p->nhist < NHIST)
         p->nhist++;
      classify(p);
      p->watch++;
      pthread_cond_broadcast(&p->cv);
   }
   pthread_mutex_unlock(&p->m);
   return NULL;
}

static void
log_period(struct xpace *p, uint64_t t)
{
   if (!p->log || t - p->logt < 2000 * MS)
      return;
   const double s = (t - p->logt) / 1e9;
   plog(p, "%.1f presents/s (%u paced, %u held, %u holds cut): %.2f ms between images, %d of %d in a row | hold "
        "mean %.2f max %.2f ms | late max %.2f | present call max %.2f, lock wait max %.2f, submit max %.2f | acquire "
        "blocked %.1f ms/s (max %.2f) | ready-present mean %.2f ms", p->l_pres / s, p->l_active, p->l_held, p->l_cut,
        p->T, p->inrow, NHIST - 1, p->l_held ? p->l_hold / p->l_held : 0, p->l_hold_max, p->l_late_max, p->l_call_max,
        p->l_lockw_max, p->l_sub_max, p->l_acq / s, p->l_acq_max, p->l_pres ? p->l_lat / p->l_pres : 0);
   fflush(p->log);
   p->logt = t;
   p->l_pres = p->l_active = p->l_held = p->l_cut = 0;
   p->l_hold = p->l_hold_max = p->l_late_max = p->l_call_max = p->l_lockw_max = p->l_acq = p->l_acq_max = 0;
   p->l_lat = p->l_sub_max = 0;
}

/* ---- the presenter ---- */
static VkResult
present_job(struct xpace *p, struct pjob *j, double *call_ms, double *lockw_ms)
{
   VkPresentIdKHR pid = { .sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR, .swapchainCount = 1, .pPresentIds = &j->id };
   VkSwapchainPresentFenceInfoKHR pf = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR,
                                         .swapchainCount = 1, .pFences = &j->pfence };
   VkSwapchainPresentModeInfoKHR pm = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR,
                                        .swapchainCount = 1, .pPresentModes = &j->mode };
   VkPresentId2KHR pid2 = { .sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR, .swapchainCount = 1, .pPresentIds = &j->id2 };
   VkPresentTimingsInfoEXT pt = { .sType = VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT, .swapchainCount = 1,
                                  .pTimingInfos = &j->timing };
   const void *next = NULL;
   if (j->has_id)
      pid.pNext = next, next = &pid;
   if (j->has_id2)
      pid2.pNext = next, next = &pid2;
   if (j->has_timing)
      pt.pNext = next, next = &pt;
   if (j->has_pfence)
      pf.pNext = next, next = &pf;
   if (j->has_mode)
      pm.pNext = next, next = &pm;
   VkResult res = VK_SUCCESS;
   VkPresentInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = next, .waitSemaphoreCount = 1,
                           .pWaitSemaphores = &j->s->sem[j->idx], .swapchainCount = 1, .pSwapchains = &j->s->h,
                           .pImageIndices = &j->idx, .pResults = &res };
   const uint64_t t0 = now_ns();
   __atomic_add_fetch(&j->s->want, 1, __ATOMIC_SEQ_CST);
   pthread_mutex_lock(&j->s->m);
   __atomic_sub_fetch(&j->s->want, 1, __ATOMIC_SEQ_CST);
   QLOCK(j->q);
   const uint64_t t1 = now_ns();
   VkResult r = p->QueuePresentKHR(j->qh, &pi);
   QUNLOCK(j->q);
   pthread_mutex_unlock(&j->s->m);
   *lockw_ms = (t1 - t0) / 1e6;
   *call_ms = (now_ns() - t1) / 1e6;
   return r == VK_SUCCESS ? res : r;
}

static void *
presenter_main(void *arg)
{
   struct xpace *p = arg;
   pthread_mutex_lock(&p->m);
   for (;;) {
      while (!p->quit && p->head == p->tail)
         pthread_cond_wait(&p->cv, &p->m);
      if (p->quit)
         break;
      struct pjob *j = &p->jobs[p->head % NJOB];
      uint64_t target = 0, ready = 0;
      bool paced = false, cut = false;
      if (p->active) {
         /* wait for the image to be ready (bounded), then space it from the last present */
         struct timespec ts;
         abs_ts(&ts, j->call + 100 * MS);
         while (!p->quit && !j->watched && pthread_cond_timedwait(&p->cv, &p->m, &ts) != ETIMEDOUT)
            ;
         if (j->watched && p->active) {
            /* at the images' own mean rate */
            paced = true;
            ready = j->ready;
            const double per = p->T;
            const uint64_t D = (uint64_t)(p->K * per * 1e6);
            target = p->last_out + D > ready ? p->last_out + D : ready;
            const double hold = (double)(target - ready) / 1e6;
            if (hold > 4.0 * per + 2.0 || hold > 60.0)
               target = ready, cut = true;
         }
      }
      pthread_mutex_unlock(&p->m);
      if (target)
         sleep_until(target);
      const uint64_t out = now_ns();
      double call_ms, lockw_ms;
      VkResult r = present_job(p, j, &call_ms, &lockw_ms);
      pthread_mutex_lock(&p->m);
      p->last_out = out;
      if (r != VK_SUCCESS && !j->s->sticky) {
         j->s->sticky = r;
         plog(p, "deferred present: %d (presents of this swap chain pass through from now on)", r);
      }
      p->l_pres++;
      if (paced) {
         p->l_active++;
         const double hold = (double)(out - ready) / 1e6, late = target ? (double)(out - target) / 1e6 : 0;
         if (target > ready) {
            p->l_held++;
            p->l_hold += hold;
         }
         if (hold > p->l_hold_max)
            p->l_hold_max = hold;
         if (late > p->l_late_max)
            p->l_late_max = late;
         p->l_cut += cut;
      }
      if (call_ms > p->l_call_max)
         p->l_call_max = call_ms;
      if (lockw_ms > p->l_lockw_max)
         p->l_lockw_max = lockw_ms;
      if (j->watched)
         p->l_lat += (double)(out > j->ready ? out - j->ready : 0) / 1e6;
      if (p->trace)
         plog(p, "P %u call %.3f ready %.3f out %.3f%s", j->idx, (j->call - p->t0) / 1e6,
              j->watched ? (j->ready - p->t0) / 1e6 : -1.0, (out - p->t0) / 1e6, paced ? " paced" : "");
      log_period(p, out);
      __atomic_sub_fetch(&j->s->pending, 1, __ATOMIC_RELEASE);   /* acquire reads it without p->m */
      p->head++;
      pthread_cond_broadcast(&p->cv);
   }
   pthread_mutex_unlock(&p->m);
   return NULL;
}

/* ---- vkQueuePresentKHR ---- */
/* Not armed: has the time come? Frame generation shows in the calls already: several presents in a row for each
 * rendered frame (a sixth of the last 48 calls less than half the mean time after the one before, in 8 checks in a
 * row). The rule itself then works on when the images are ready, which the calls do not say. */
static bool
arm(struct xpace *p, uint64_t call)
{
   if (__atomic_load_n(&p->armed, __ATOMIC_ACQUIRE))
      return true;
   bool yes = false;
   pthread_mutex_lock(&p->m);
   p->chist[p->chpos] = call;
   p->chpos = (p->chpos + 1) % NHIST;
   if (p->nchist < NHIST)
      p->nchist++;
   if (p->nchist == NHIST) {
      /* chpos is the oldest one now */
      const double avg = (double)(call - p->chist[p->chpos]) / (NHIST - 1) / 1e6;
      int tiny = 0;
      for (unsigned i = 1; i < NHIST; i++)
         tiny += (double)(p->chist[(p->chpos + i) % NHIST] - p->chist[(p->chpos + i - 1) % NHIST]) / 1e6 < 0.5 * avg;
      const bool ok = avg >= 2.0 && avg <= 50.0 && tiny * 6 >= (int)(NHIST - 1);
      p->cgood = ok ? p->cgood + 1 : 0;
      if (p->cgood >= 8) {
         yes = true;
         p->nhist = p->hpos = 0;
         p->good = p->bad = 0;
         p->bad_from = p->off_at = p->off_hold = 0;   /* the rule's hold starts over */
         p->flaps = 0;
         p->active = false;
         p->idle_since = 0;
         __atomic_store_n(&p->armed, true, __ATOMIC_RELEASE);
         plog(p, "presents in a row (%.2f ms between calls on average, %d of the last %d right behind another): "
              "they are deferred from here on", avg, tiny, NHIST - 1);
      }
   }
   pthread_mutex_unlock(&p->m);
   return yes;
}

static VkResult
present_through(struct xpace *p, VkQueue queue, const VkPresentInfoKHR *pi)
{
   struct psw *ss[MAXSW];
   uint32_t n = 0;
   flush(p, NULL);
   for (uint32_t i = 0; i < pi->swapchainCount && n < MAXSW; i++) {
      struct psw *s = psw_of(p, pi->pSwapchains[i]);
      if (s)
         ss[n++] = s;
   }
   struct pq *q = pq_of(p, queue);
   for (uint32_t i = 0; i < n; i++)
      pthread_mutex_lock(&ss[i]->m);
   QLOCK(q);
   VkResult r = p->QueuePresentKHR(queue, pi);
   QUNLOCK(q);
   for (uint32_t i = n; i-- > 0;)
      pthread_mutex_unlock(&ss[i]->m);
   return r;
}

VkResult
xpace_present(struct xpace *p, VkQueue queue, const VkPresentInfoKHR *pi)
{
   const uint64_t call = now_ns();
   struct psw *s = pi->swapchainCount == 1 ? psw_of(p, pi->pSwapchains[0]) : NULL;
   struct pjob j = { .s = s, .call = call };
   bool unknown = !s || s->sticky || pi->waitSemaphoreCount > 16 || pi->pImageIndices[0] >= s->n;
   for (const VkBaseInStructure *e = pi->pNext; e && !unknown; e = e->pNext) {
      switch (e->sType) {
      case VK_STRUCTURE_TYPE_PRESENT_ID_KHR: {
         const VkPresentIdKHR *x = (const void *)e;
         if (x->pPresentIds)
            j.has_id = true, j.id = x->pPresentIds[0];
         break;
      }
      case VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR: {
         const VkPresentId2KHR *x = (const void *)e;
         if (x->pPresentIds)
            j.has_id2 = true, j.id2 = x->pPresentIds[0];
         break;
      }
      case VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT: {
         /* a target time is a "not before": the layer's own time comes first, the driver's wait for the target after */
         const VkPresentTimingsInfoEXT *x = (const void *)e;
         if (x->pTimingInfos && x->pTimingInfos[0].pNext)
            unknown = true;
         else if (x->pTimingInfos)
            j.has_timing = true, j.timing = x->pTimingInfos[0];
         break;
      }
      case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR: {
         const VkSwapchainPresentFenceInfoKHR *x = (const void *)e;
         if (x->pFences[0])
            j.has_pfence = true, j.pfence = x->pFences[0];
         break;
      }
      case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR: {
         const VkSwapchainPresentModeInfoKHR *x = (const void *)e;
         j.has_mode = true, j.mode = x->pPresentModes[0];
         break;
      }
      default:
         unknown = true;
      }
   }
   if (!unknown && !arm(p, call)) {
      if (p->trace)
         plog(p, "T %u call %.3f", pi->pImageIndices[0], (call - p->t0) / 1e6);
      return present_through(p, queue, pi);
   }
   if (unknown) {
      static bool said;
      if (!said && s && !s->sticky) {
         said = true;
         plog(p, "a present the layer does not defer (%u swap chains, pNext %d): passed through",
              pi->swapchainCount, pi->pNext ? ((const VkBaseInStructure *)pi->pNext)->sType : 0);
      }
      return present_through(p, queue, pi);
   }
   const uint32_t idx = pi->pImageIndices[0];
   j.idx = idx;
   j.q = pq_of(p, queue);
   j.qh = queue;
   pthread_mutex_lock(&p->m);
   /* the image's fence is free once the watcher saw its last use signalled (the image was presented and acquired
    * again since, so this is a formality); a full ring waits for the presenter */
   while (!p->quit && (s->busy[idx] || p->tail - (p->head < p->watch ? p->head : p->watch) >= NJOB))
      pthread_cond_wait(&p->cv, &p->m);
   pthread_mutex_unlock(&p->m);
   VkPipelineStageFlags stages[16];
   for (uint32_t i = 0; i < pi->waitSemaphoreCount; i++)
      stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
   VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = pi->waitSemaphoreCount,
                       .pWaitSemaphores = pi->pWaitSemaphores, .pWaitDstStageMask = stages, .signalSemaphoreCount = 1,
                       .pSignalSemaphores = &s->sem[idx] };
   const uint64_t ts = now_ns();
   VkResult r, rp = VK_SUCCESS;
   if (p->mode == 2)
      pthread_mutex_lock(&s->m);   /* the presenter's order: swap chain, then queue */
   QLOCK(j.q);
   r = p->QueueSubmit(queue, 1, &si, s->fence[idx]);
   const double sub_ms = (now_ns() - ts) / 1e6;
   if (r == VK_SUCCESS && p->mode == 2) {
      /* measuring only: the present stays here, after the layer's semaphore */
      VkPresentInfoKHR pi2 = *pi;
      pi2.waitSemaphoreCount = 1;
      pi2.pWaitSemaphores = &s->sem[idx];
      rp = p->QueuePresentKHR(queue, &pi2);
   }
   QUNLOCK(j.q);
   if (p->mode == 2)
      pthread_mutex_unlock(&s->m);
   if (r != VK_SUCCESS) {
      plog(p, "the layer's submission failed: %d", r);
      return r;
   }
   pthread_mutex_lock(&p->m);
   if (sub_ms > p->l_sub_max)
      p->l_sub_max = sub_ms;
   s->busy[idx] = true;
   p->jobs[p->tail % NJOB] = j;
   if (p->mode == 2) {
      /* the watcher still times it; there is nothing to present later */
      p->l_pres++;
      if (p->trace)
         plog(p, "C %u call %.3f", idx, (call - p->t0) / 1e6);
      log_period(p, now_ns());
   } else {
      __atomic_add_fetch(&s->pending, 1, __ATOMIC_RELEASE);   /* acquire reads it without p->m */
   }
   p->tail++;
   if (p->mode == 2)
      p->head = p->tail;
   pthread_cond_broadcast(&p->cv);
   pthread_mutex_unlock(&p->m);
   if (p->mode == 1 && pi->pResults)
      pi->pResults[0] = VK_SUCCESS;
   return rp;
}

/* ---- the queue commands: serialised with the presenter ---- */
#define QWRAP(name, params, args) \
   static VKAPI_ATTR VkResult VKAPI_CALL p_##name params \
   { \
      struct xpace *p = pace_of(queue); \
      struct pq *q = pq_of(p, queue); \
      QLOCK(q); \
      VkResult r = p->name args; \
      QUNLOCK(q); \
      return r; \
   }
QWRAP(QueueSubmit, (VkQueue queue, uint32_t n, const VkSubmitInfo *si, VkFence f), (queue, n, si, f))
QWRAP(QueueSubmit2, (VkQueue queue, uint32_t n, const VkSubmitInfo2 *si, VkFence f), (queue, n, si, f))
QWRAP(QueueSubmit2KHR, (VkQueue queue, uint32_t n, const VkSubmitInfo2 *si, VkFence f), (queue, n, si, f))
QWRAP(QueueBindSparse, (VkQueue queue, uint32_t n, const VkBindSparseInfo *bi, VkFence f), (queue, n, bi, f))
QWRAP(QueueWaitIdle, (VkQueue queue), (queue))

static VKAPI_ATTR VkResult VKAPI_CALL
p_DeviceWaitIdle(VkDevice device)
{
   struct xpace *p = pace_of(device);
   const int n = __atomic_load_n(&p->nq, __ATOMIC_ACQUIRE);
   for (int i = 0; i < n; i++)
      pthread_mutex_lock(&p->qs[i].m);
   VkResult r = p->DeviceWaitIdle(device);
   for (int i = n; i-- > 0;)
      pthread_mutex_unlock(&p->qs[i].m);
   return r;
}

/* ---- the swap chain commands ---- */
static VkResult
acquire(struct xpace *p, struct psw *s, uint64_t timeout, VkResult (*call)(void *, uint64_t), void *ctx)
{
   /* not armed and nothing queued: no present of this swap chain is, or can come, on the layer's thread while the
    * application is in here (it may not present and acquire on one swap chain at once) */
   if (!s || (!__atomic_load_n(&p->armed, __ATOMIC_ACQUIRE) && !__atomic_load_n(&s->pending, __ATOMIC_ACQUIRE)))
      return call(ctx, timeout);
   const uint64_t t0 = now_ns(), end = timeout > UINT64_MAX - t0 ? UINT64_MAX : t0 + timeout;
   VkResult r;
   for (;;) {
      const uint64_t t = now_ns();
      const uint64_t left = end > t ? end - t : 0;
      while (__atomic_load_n(&s->want, __ATOMIC_SEQ_CST))
         sleep_until(now_ns() + 20000);
      pthread_mutex_lock(&s->m);
      r = call(ctx, left < MS / 2 ? left : MS / 2);
      pthread_mutex_unlock(&s->m);
      if ((r != VK_TIMEOUT && r != VK_NOT_READY) || now_ns() >= end)
         break;
   }
   if (timeout && r == VK_NOT_READY)
      r = VK_TIMEOUT;
   const double ms = (now_ns() - t0) / 1e6;
   if (ms > 0.1) {
      pthread_mutex_lock(&p->m);
      p->l_acq += ms;
      if (ms > p->l_acq_max)
         p->l_acq_max = ms;
      pthread_mutex_unlock(&p->m);
   }
   return r;
}

struct acq1 { struct xpace *p; VkDevice d; VkSwapchainKHR sw; VkSemaphore sem; VkFence f; uint32_t *idx; };
static VkResult
acq1_call(void *c, uint64_t timeout)
{
   struct acq1 *a = c;
   return a->p->AcquireNextImageKHR(a->d, a->sw, timeout, a->sem, a->f, a->idx);
}
static VKAPI_ATTR VkResult VKAPI_CALL
p_AcquireNextImageKHR(VkDevice device, VkSwapchainKHR sw, uint64_t timeout, VkSemaphore sem, VkFence f, uint32_t *idx)
{
   struct xpace *p = pace_of(device);
   struct acq1 a = { p, device, sw, sem, f, idx };
   return acquire(p, psw_of(p, sw), timeout, acq1_call, &a);
}

struct acq2 { struct xpace *p; VkDevice d; VkAcquireNextImageInfoKHR info; uint32_t *idx; };
static VkResult
acq2_call(void *c, uint64_t timeout)
{
   struct acq2 *a = c;
   a->info.timeout = timeout;
   return a->p->AcquireNextImage2KHR(a->d, &a->info, a->idx);
}
static VKAPI_ATTR VkResult VKAPI_CALL
p_AcquireNextImage2KHR(VkDevice device, const VkAcquireNextImageInfoKHR *info, uint32_t *idx)
{
   struct xpace *p = pace_of(device);
   struct acq2 a = { p, device, *info, idx };
   return acquire(p, psw_of(p, info->swapchain), info->timeout, acq2_call, &a);
}

static VKAPI_ATTR void VKAPI_CALL
p_SetHdrMetadataEXT(VkDevice device, uint32_t n, const VkSwapchainKHR *sws, const VkHdrMetadataEXT *md)
{
   struct xpace *p = pace_of(device);
   struct psw *s = n == 1 ? psw_of(p, sws[0]) : NULL;
   flush(p, s);   /* the metadata belongs to the presents after it */
   if (s)
      pthread_mutex_lock(&s->m);
   p->SetHdrMetadataEXT(device, n, sws, md);
   if (s)
      pthread_mutex_unlock(&s->m);
}

static VKAPI_ATTR VkResult VKAPI_CALL
p_ReleaseSwapchainImagesKHR(VkDevice device, const VkReleaseSwapchainImagesInfoKHR *ri)
{
   struct xpace *p = pace_of(device);
   struct psw *s = psw_of(p, ri->swapchain);
   PFN_vkReleaseSwapchainImagesKHR f = p->ReleaseSwapchainImagesKHR ? p->ReleaseSwapchainImagesKHR
                                                                    : p->ReleaseSwapchainImagesEXT;
   if (s)
      pthread_mutex_lock(&s->m);
   VkResult r = f(device, ri);
   if (s)
      pthread_mutex_unlock(&s->m);
   return r;
}

static void
psw_free(struct xpace *p, struct psw *s)
{
   for (uint32_t i = 0; i < s->n; i++) {
      if (s->sem[i])
         p->DestroySemaphore(p->dev, s->sem[i], NULL);
      if (s->fence[i])
         p->DestroyFence(p->dev, s->fence[i], NULL);
   }
   pthread_mutex_destroy(&s->m);
   memset(s, 0, sizeof(*s));
}

static VKAPI_ATTR VkResult VKAPI_CALL
p_CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *alloc,
                     VkSwapchainKHR *out)
{
   struct xpace *p = pace_of(device);
   struct psw *old = psw_of(p, ci->oldSwapchain);
   if (old) {
      flush(p, old);
      pthread_mutex_lock(&old->m);
   }
   /* the presenter holds images until their time: more images, so that the game's acquire does not wait for them */
   VkSwapchainCreateInfoKHR ci2 = *ci;
   if (p->mode == 1)
      ci2.minImageCount += (uint32_t)p->extra_images;
   VkResult r = p->CreateSwapchainKHR(device, &ci2, alloc, out);
   if (r != VK_SUCCESS && ci2.minImageCount != ci->minImageCount)
      r = p->CreateSwapchainKHR(device, ci, alloc, out);
   if (old)
      pthread_mutex_unlock(&old->m);
   if (r != VK_SUCCESS)
      return r;
   uint32_t n = 0;
   if (p->GetSwapchainImagesKHR(device, *out, &n, NULL) < 0 || !n || n > MAXIMG) {
      plog(p, "swap chain %#llx: %u images, not paced", (unsigned long long)*out, n);
      return r;
   }
   pthread_mutex_lock(&p->m);
   struct psw *s = NULL;
   for (int i = 0; i < MAXSW && !s; i++)
      if (!p->sws[i].h)
         s = &p->sws[i];
   pthread_mutex_unlock(&p->m);
   if (!s) {
      plog(p, "swap chain %#llx: too many swap chains, not paced", (unsigned long long)*out);
      return r;
   }
   bool ok = true;
   for (uint32_t i = 0; i < n && ok; i++) {
      VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
      VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
      ok = p->CreateSemaphore(device, &sci, NULL, &s->sem[i]) == VK_SUCCESS &&
           p->CreateFence(device, &fci, NULL, &s->fence[i]) == VK_SUCCESS;
   }
   s->n = n;
   pthread_mutex_init(&s->m, NULL);
   if (!ok) {
      psw_free(p, s);
      plog(p, "swap chain %#llx: no semaphores, not paced", (unsigned long long)*out);
      return r;
   }
   pthread_mutex_lock(&p->m);
   s->h = *out;   /* from now on psw_of finds it */
   pthread_mutex_unlock(&p->m);
   plog(p, "swap chain %#llx: %u images (min %u), %ux%u, present mode %d, old %#llx", (unsigned long long)*out, n,
        ci->minImageCount, ci->imageExtent.width, ci->imageExtent.height, ci->presentMode,
        (unsigned long long)ci->oldSwapchain);
   return r;
}

static VKAPI_ATTR void VKAPI_CALL
p_DestroySwapchainKHR(VkDevice device, VkSwapchainKHR sw, const VkAllocationCallbacks *alloc)
{
   struct xpace *p = pace_of(device);
   struct psw *s = psw_of(p, sw);
   if (!s) {
      p->DestroySwapchainKHR(device, sw, alloc);
      return;
   }
   flush(p, s);
   pthread_mutex_lock(&p->m);
   for (;;) {   /* the watcher is done with its fences */
      bool busy = false;
      for (uint32_t i = 0; i < s->n; i++)
         busy |= s->busy[i];
      if (!busy || p->quit || p->watch == p->tail)
         break;
      pthread_cond_wait(&p->cv, &p->m);
   }
   s->h = 0;
   pthread_mutex_unlock(&p->m);
   pthread_mutex_lock(&s->m);
   p->DestroySwapchainKHR(device, sw, alloc);
   pthread_mutex_unlock(&s->m);
   /* the presents may still wait for the semaphores on the GPU */
   p_DeviceWaitIdle(device);
   psw_free(p, s);
   plog(p, "swap chain %#llx destroyed", (unsigned long long)sw);
}

/* ---- device ---- */
struct xpace *
xpace_create(VkDevice device, PFN_vkGetDeviceProcAddr gdpa)
{
   const char *e = getenv("XMX_LAYER_PACE");
   if (!e || !*e || !strcmp(e, "0"))
      return NULL;
   struct xpace *p = calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   p->mode = !strcmp(e, "log") ? 2 : 1;
   p->armed = p->mode == 2;   /* measuring: every present from the first one */
   p->dev = device;
   p->key = (uint64_t)(uintptr_t)(*(void **)device);
#define X(n) p->n = (PFN_vk##n)gdpa(device, "vk" #n);
   PACE_FNS(X)
#undef X
   const char *k = getenv("XMX_LAYER_PACE_K");
   p->K = k ? atof(k) : 0.97;
   const char *xi = getenv("XMX_LAYER_PACE_IMAGES");
   p->extra_images = xi ? atoi(xi) : 2;
   if (p->extra_images < 0 || p->extra_images > 4)
      p->extra_images = 2;
   if (!(p->K > 0.5 && p->K <= 1.2))
      p->K = 0.97;
   p->t0 = p->logt = now_ns();
   const char *lf = getenv("XMX_LAYER_PACE_LOG");
   if (lf && *lf)
      p->log = fopen(lf, "a");
   p->trace = getenv("XMX_LAYER_PACE_TRACE") && !strcmp(getenv("XMX_LAYER_PACE_TRACE"), "1");
   /* the log's times are ms since this moment, which is this many ns on CLOCK_MONOTONIC (to set them beside other
    * time lines, the display's refreshes for one) */
   plog(p, "clock: 0 ms = %llu ns", (unsigned long long)p->t0);
   const char *ab = getenv("XMX_LAYER_PACE_AB");
   if (ab && atof(ab) >= 1.0)
      p->ab_ns = (uint64_t)(atof(ab) * 1e9);
   if (!p->QueueSubmit || !p->QueuePresentKHR || !p->AcquireNextImageKHR || !p->CreateSwapchainKHR ||
       !p->DestroySwapchainKHR || !p->GetSwapchainImagesKHR || !p->WaitForFences || !p->ResetFences) {
      plog(p, "no swap chain on this device: no pacing");
      if (p->log)
         fclose(p->log);
      free(p);
      return NULL;
   }
   pthread_mutex_init(&p->m, NULL);
   pthread_condattr_t ca;
   pthread_condattr_init(&ca);
   pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
   pthread_cond_init(&p->cv, &ca);
   pthread_condattr_destroy(&ca);
   bool ok = pthread_create(&p->watcher, NULL, watcher_main, p) == 0;
   if (ok && p->mode == 1 && pthread_create(&p->presenter, NULL, presenter_main, p) != 0) {
      pthread_mutex_lock(&p->m);
      p->quit = true;
      pthread_cond_broadcast(&p->cv);
      pthread_mutex_unlock(&p->m);
      pthread_join(p->watcher, NULL);
      ok = false;
   }
   if (!ok) {
      plog(p, "no threads: no pacing");
      if (p->log)
         fclose(p->log);
      free(p);
      return NULL;
   }
   p->threads = true;
   pthread_setname_np(p->watcher, "xmx-pace-watch");
   if (p->mode == 1)
      pthread_setname_np(p->presenter, "xmx-pace");
   pthread_mutex_lock(&paces_m);
   int slot = -1;
   for (int i = 0; i < 4 && slot < 0; i++)
      if (!paces[i])
         slot = i;
   if (slot >= 0)
      __atomic_store_n(&paces[slot], p, __ATOMIC_RELEASE);
   pthread_mutex_unlock(&paces_m);
   if (slot < 0) {
      xpace_destroy(p);
      return NULL;
   }
   plog(p, "pacing %s (pid %d), K %.3f", p->mode == 1 ? "on" : "measuring only", (int)getpid(), p->K);
   return p;
}

void
xpace_destroy(struct xpace *p)
{
   if (!p)
      return;
   flush(p, NULL);
   pthread_mutex_lock(&p->m);
   p->quit = true;
   pthread_cond_broadcast(&p->cv);
   pthread_mutex_unlock(&p->m);
   if (p->threads) {
      pthread_join(p->watcher, NULL);
      if (p->mode == 1)
         pthread_join(p->presenter, NULL);
   }
   pthread_mutex_lock(&paces_m);
   for (int i = 0; i < 4; i++)
      if (paces[i] == p)
         paces[i] = NULL;
   pthread_mutex_unlock(&paces_m);
   if (p->DeviceWaitIdle)
      p->DeviceWaitIdle(p->dev);
   for (int i = 0; i < MAXSW; i++)
      if (p->sws[i].n)
         psw_free(p, &p->sws[i]);
   for (int i = 0; i < p->nq; i++)
      pthread_mutex_destroy(&p->qs[i].m);
   plog(p, "device gone");
   if (p->log)
      fclose(p->log);
   pthread_cond_destroy(&p->cv);
   pthread_mutex_destroy(&p->m);
   free(p);
}

PFN_vkVoidFunction
xpace_proc(VkDevice device, const char *name)
{
   if (!device || strncmp(name, "vk", 2))
      return NULL;
   struct xpace *p = pace_of(device);
   if (!p)
      return NULL;
#define P(n) if (!strcmp(name + 2, #n)) return p->n ? (PFN_vkVoidFunction)p_##n : NULL
   P(QueueSubmit); P(QueueSubmit2); P(QueueSubmit2KHR); P(QueueBindSparse); P(QueueWaitIdle); P(DeviceWaitIdle);
   P(AcquireNextImageKHR); P(AcquireNextImage2KHR); P(SetHdrMetadataEXT); P(CreateSwapchainKHR);
   P(DestroySwapchainKHR);
#undef P
   if (!strcmp(name, "vkReleaseSwapchainImagesKHR") || !strcmp(name, "vkReleaseSwapchainImagesEXT"))
      return p->ReleaseSwapchainImagesKHR || p->ReleaseSwapchainImagesEXT ? (PFN_vkVoidFunction)p_ReleaseSwapchainImagesKHR
                                                                         : NULL;
   return NULL;
}
