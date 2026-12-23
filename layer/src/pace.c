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
 *    behind another one (less than 0.4 of the time between images: image_time), an image goes out at
 *    max(ready, previous present + K * that time), whatever its place in a rendered frame: frame generation's
 *    images come out at their own rate. Holds are bounded (four of those times + 2 ms, 60 ms), and where the game
 *    itself waits for the held images, the images follow each other faster (pace_step). Otherwise each image is
 *    presented as soon as it is dequeued (no wait for the GPU).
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
 * images a second became ready in each stretch ("ab: ..."): what pacing costs in frame rate, read off one launch.
 *
 * Holds cost frame rate where the game waits for an image the layer holds after the GPU made it, in two places (Arc
 * B390, SteamOS, December 2026). A release ends such a wait: the presenter presents images it holds made at once, in
 * order (with any present queued before one), and paces the rest from there.
 *  - the acquire: vkd3d-proton's queue thread found no free image while the layer held some (Forza Horizon 6 with
 *    FSR_FG=inject: acquire blocked 731 ms a second, 3% fewer images). A step of the acquire that finds none while the
 *    layer holds a made image of that swap chain releases the oldest of them; while it holds one, the first step does
 *    not wait, so that comes at once. Forza Horizon 6 at 3x, 3 runs each: 2% of the images lost to the holds
 *    (benchmark 118-119 against 121), and refreshes with a new image 119 a second (1% low 48-51) against 85 (32).
 *    XMX_LAYER_PACE_RELEASE_ALL=1 releases every made image there: 90-102 (45-48), the ones right behind another
 *    replaced under gamescope (see the present wait);
 *  - the present wait: in FIFO with VK_KHR_present_wait, vkd3d-proton lets Present return only once fewer than its
 *    frame latency L of its presents are unfinished, and a present is finished when the present wait for its id
 *    returns (its wait thread waits for one present after the other). A held present is shown later, and the game's
 *    Present waits for it (Resident Evil 4 with OFLOW_FG and vkd3d-proton's frame latency of 3, under SteamOS's
 *    frame limit: 9.2-9.6% fewer images; CONTROL under the limit: 2.8%). The layer sees the id of every present and
 *    the return of every present wait (vkWaitForPresentKHR, vkWaitForPresent2KHR), so at each present call it counts
 *    the unfinished presents U, that one included. U reaches L only while the game waits in that Present, which
 *    makes no further present until the oldest unfinished one is finished: if the layer holds that one with its
 *    image made (or once it is made), it releases. That the wait thread waits for the oldest unfinished present is no
 *    reason by itself: it always does. L is not known here: vkd3d-proton reads it from the Win32 environment, where
 *    the shim may have set it, when the D3D12 swap chain is made. The layer takes the most U seen at a present call,
 *    and at least VKD3D_SWAPCHAIN_LATENCY_FRAMES of its own environment or 3 (the shim only raises it, to a frame's
 *    presents + 2). Until a game has reached its L, a release can come at a lower U; the next present call shows it
 *    (it comes while the released present is unfinished: "not needed" in the log) and the estimate rises with it.
 *    Where L is below that floor (IGDEXT_XEFG_LATENCY_FRAMES=1 or 2), the present wait never releases.
 *    A release there presents the image the game waits for right after the one before (CONTROL at 4x: half the
 *    images, 1.8-2.6 ms after the one before in the median), and the swap chain under gamescope is MAILBOX: the one
 *    before is replaced. CONTROL lost no images to the holds with it (1.3% without) but showed them less evenly than
 *    without pacing (the refreshes with a new image, 1% low: 44-50 per second against 62-64; 80 without the release).
 *    So it releases at the frame latency only with XMX_LAYER_PACE_RELEASE=2, and the log counts the releases there
 *    would have been ("due"). Without either it does not take the present waits at all: the application calls the
 *    driver's own (xpace_proc). Resident Evil 4 with OFLOW_FG, whose frame latency the hook raises to a frame's
 *    presents + 2, lost 1% to the holds; with vkd3d-proton's 3 (XESS_LATENCY_FRAMES=off) 9.2%. XMX_LAYER_PACE_RELEASE=0: no release at all.
 * The 2 s line also says what holding the images cost, read off rather than measured by turns, and for the log only:
 * the releases (images, ms of holds cut); the time the game waited while the layer held a made image it needed (an
 * acquire; a Present at its frame latency); the present waits on held presents; the application's queue commands'
 * waits for the queue lock while the layer presents; and from the DRM fdinfo of the process (xe: drm-cycles and
 * drm-total-cycles, i915: drm-engine in ns; the render and compute engines) the game's GPU busy share and the GPU time
 * left idle while the layer held the game back: est. cost = that idle time / the time. fdinfo is read on a thread of
 * the layer at the start and the end of such a wait (2 ms apart at least) and once a second, only with the log and
 * XMX_LAYER_PACE_GPU=1: a read took 0.5 to 2.8 ms, up to 380 ms a second, and the GPU idles after a hold rather than
 * in it (est. cost 0.36% where the holds cost 9.2% of the images). The "ab:" lines carry the same for each
 * stretch.
 * SteamOS's frame limit: while it is on, no image goes out sooner after the one before than the display takes it
 * (limit_floor).
 * A stall (the log only): where no present has been called for 5 s, a line says once what the layer's threads wait
 * for and how many of the application's threads wait in the layer (acquire, present wait, room in the queue, the
 * queue to empty), so that a game that hangs shows whether it hangs in the layer. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <drm/drm.h>

#include "pace.h"

#define MAXQ 16
#define MAXSW 8
#define MAXIMG 16
#define NJOB 64
#define NHIST 48
#define NSPAN 12                /* images that are whole rendered frames at 2x, 3x and 4x (image_time) */
#define NPID 32                 /* unfinished presents followed (vkd3d-proton's frame latency is 16 at most) */
#define MS 1000000ull

#define PACE_FNS(X) \
   X(QueueSubmit) X(QueueSubmit2) X(QueueSubmit2KHR) X(QueueBindSparse) X(QueueWaitIdle) X(DeviceWaitIdle) \
   X(QueuePresentKHR) X(AcquireNextImageKHR) X(AcquireNextImage2KHR) X(CreateSwapchainKHR) X(DestroySwapchainKHR) \
   X(GetSwapchainImagesKHR) X(SetHdrMetadataEXT) X(ReleaseSwapchainImagesKHR) X(ReleaseSwapchainImagesEXT) \
   X(CreateSemaphore) X(DestroySemaphore) X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) \
   X(WaitForPresentKHR) X(WaitForPresent2KHR)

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
   VkResult sticky;             /* (atomic) a deferred present or a fence failed: presents pass through until the swap
                                 * chain is gone */
   int pending;                 /* queued presents not presented yet */
   int want;                    /* the presenter waits for m: a polling acquire steps aside (mutexes are not fair) */
   /* the present ids and the application's present waits (the release at the frame latency; p->m) */
   uint64_t pid[NPID];          /* the presents called and not finished, oldest first (a ring from pid0): their ids */
   uint64_t pjob[NPID];         /* ... and their jobs on the layer's thread (index + 1; 0: passed through) */
   unsigned pid0, npid;
   uint64_t done;               /* the highest id a present wait has returned for: every present up to it is finished */
   unsigned waits;              /* present waits returned (0: the application does not wait, the ids say nothing) */
   unsigned lat;                /* the most unfinished presents seen at a present call: the frame latency, estimated */
   uint64_t blk_id, blk_from;   /* the present a Present waits for (U reached the frame latency), since (0: none) */
   uint64_t hb_from;            /* ... since when the layer holds it with its image made (0: it does not) */
   uint64_t rel_id;             /* the present a release at the frame latency was for: the next call shows if needed */
   uint64_t pw_id, pw_from;     /* a present wait for a present the layer holds, since (pw_from 0: no longer held) */
   bool acq_wait;               /* an acquire waits while the layer holds a made image of this swap chain ... */
   uint64_t acq_from;           /* ... since (0: no longer) */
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

/* what holding the images cost the application (the log only): per 2 s line, per A/B stretch and in all */
struct pcost {
   unsigned rel_acq, rel_pw;    /* releases: an acquire found no image; a Present waited at its frame latency */
   unsigned due_acq, due_pw;    /* ... the same with XMX_LAYER_PACE_RELEASE=0: releases there would have been */
   unsigned rel_img, rel_extra; /* ... images they presented; releases at the frame latency that were not needed */
   double cut;                  /* ms of holds the releases cut */
   double acq, blk;             /* ms the game waited while the layer held a made image it needed: acquire, Present */
   double pw;                   /* ms of present waits for presents the layer held */
   double flw;                  /* ms a Present waited at its frame latency in all (the display's part included) */
};

/* the game's GPU time from DRM fdinfo (render and compute engines, every DRM client of the process) */
#define GPU_FDS 16
#define GPU_CLS 6
struct gcls {
   char name[12];
   uint64_t busy, total;        /* busy cycles and the GPU's timestamp (xe), or busy ns (i915: total 0) */
   unsigned cap;                /* engines of the class */
};
struct gsample {
   uint64_t t, sig;             /* ns (CLOCK_MONOTONIC); the clients it was read from */
   unsigned n;
   struct gcls c[GPU_CLS];
};
struct gtot {                   /* running totals, ns */
   uint64_t busy, span;         /* GPU busy over the time between samples */
   uint64_t idle, held, unk;    /* the time the layer held the game back: GPU idle in it, all of it, without figures */
   uint64_t reads, read_ns;
};
struct gpu {
   bool on;                     /* the thread runs (set before it starts) */
   pthread_mutex_t m;           /* everything below; taken after p->m, never before it */
   pthread_cond_t cv;
   pthread_t th;
   bool quit, req;
   unsigned hb_n;               /* waits holding the game back now (acquire, Present) ... */
   uint64_t hb_since, hb_int;   /* ... since; their time before that (ns) */
   struct gsample prev;
   bool have;
   uint64_t prev_int, last_read;
   struct gtot tot;
   /* the sampler thread's own */
   int fd[GPU_FDS];
   unsigned nfd;
   uint64_t scanned;
   bool rescan;
};

/* SteamOS's frame limit, the watcher's (limit_floor) */
struct limit {
   int fd;                      /* gamescope's file for it, -1: none */
   uint64_t at, refresh_at;     /* when the file and the display's rate were last read */
   uint64_t refresh, floor;     /* ns */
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
   double T;                    /* ms: the time between images (image_time) */
   int good, inrow;             /* checks in a row with images in a row; how many of the last ones were */
   bool active;
   bool armed;                  /* the presents are deferred; false: they pass through and only their calls count */
   uint64_t chist[NHIST];       /* not armed: when the last presents were called */
   unsigned nchist, chpos;
   int cgood;                   /* ... and the checks in a row that found calls in a row */
   uint64_t idle_since;         /* armed: since when the rule has been off (0: it is on) */
   uint64_t last_out;
   double held[NSPAN];          /* ms: how long the last images of the pacing were to be held (pace_step) */
   unsigned nheld;              /* ... how many there have been since it came on */
   uint64_t floor, slot;        /* ns from one image to the next at the least (0: none), from lim; the last one's slot */
   struct limit lim;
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
   /* the release (XMX_LAYER_PACE_RELEASE): the jobs below rel_to go out at once */
   int release;                 /* 0 none, 1 at an acquire (default), 2 also at the frame latency */
   bool release_one;            /* an acquire's release: the oldest image held made only (XMX_LAYER_PACE_RELEASE_ALL=1: all) */
   unsigned lat_floor;          /* the frame latency at least: VKD3D_SWAPCHAIN_LATENCY_FRAMES of the environment or 3 */
   unsigned lat_last;           /* ... and as learnt on the last swap chain destroyed (where a new one starts) */
   uint64_t rel_to;
   uint64_t rel_plan;           /* when the last job a release presented would have gone out (0: not known) */
   bool holding;                /* the presenter waits for the head job's image or time */
   bool presenting;             /* ... presents the head job */
   pthread_cond_t rcv;          /* its wait for the time: a release and the end wake it */
   /* a stall (the log): no present call for 5 s; what the threads wait for (all atomic) */
   uint64_t last_call;          /* the last vkQueuePresentKHR call, deferred or passed through */
   bool stall_said;             /* the stall line is written (until the next present call) */
   uint64_t pres_t0;            /* the presenter in its present (the swap chain's lock, the queue's, the call) since */
   int in_acq, in_pw, in_room, in_flush;   /* application threads in an acquire, a present wait, the wait for room in
                                              the queue, the wait for presents to go out (flush) */
   struct pq *pres_q;           /* (atomic) the queue whose lock the presenter holds to present */
   uint64_t lw_ns, lw_max;      /* (atomic) the application's queue commands waiting for that lock: ns, longest */
   unsigned lw_n;
   struct psw *last_sw;         /* the swap chain of the last present with an id (the log's frame latency) */
   struct pcost lc, sc, tc;     /* per 2 s line, per A/B stretch, in all */
   struct gpu gpu;
   struct gtot g_log, g_ab;     /* the GPU totals at the last 2 s line, at the start of the stretch */
   /* log */
   FILE *log;
   bool trace;
   uint64_t t0, logt;
   unsigned l_pres, l_active, l_held, l_cut;
   double l_hold, l_hold_max, l_late_max, l_call_max, l_lockw_max, l_acq, l_acq_max, l_lat, l_sub_max;
};

#define COST(p, f, v) ((p)->lc.f += (v), (p)->sc.f += (v), (p)->tc.f += (v))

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

/* QLOCK on the application's thread: the time it waits there while the presenter presents is counted (the log) */
static void
qlock_app(struct xpace *p, struct pq *q)
{
   if (!q || !pthread_mutex_trylock(&q->m))
      return;
   const bool pres = __atomic_load_n(&p->pres_q, __ATOMIC_RELAXED) == q;
   const uint64_t t0 = pres ? now_ns() : 0;
   pthread_mutex_lock(&q->m);
   if (!pres)
      return;
   const uint64_t w = now_ns() - t0;
   __atomic_add_fetch(&p->lw_ns, w, __ATOMIC_RELAXED);
   __atomic_add_fetch(&p->lw_n, 1, __ATOMIC_RELAXED);
   uint64_t m = __atomic_load_n(&p->lw_max, __ATOMIC_RELAXED);
   while (w > m && !__atomic_compare_exchange_n(&p->lw_max, &m, w, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
      ;
}

/* waits until no present of s (all swap chains: NULL) is queued */
static void
flush(struct xpace *p, struct psw *s)
{
   pthread_mutex_lock(&p->m);
   __atomic_add_fetch(&p->in_flush, 1, __ATOMIC_RELAXED);
   while (!p->quit && (s ? s->pending > 0 : p->head < p->tail))
      pthread_cond_wait(&p->cv, &p->m);
   __atomic_sub_fetch(&p->in_flush, 1, __ATOMIC_RELAXED);
   pthread_mutex_unlock(&p->m);
}

/* ---- the game's GPU time, from DRM fdinfo (the log only) ----
 * The sampler thread reads the fdinfo of every DRM client of the process (one file of each, found through
 * /proc/self/fd) when the layer starts and stops holding the game back (hb_mark), 2 ms apart at least, and once a
 * second. Between two samples, the busy share of the render and compute engines: xe drm-cycles-<class> over
 * drm-total-cycles-<class>, i915 drm-engine-<class> ns over the time; for each kind summed over the clients, divided by
 * its engines (drm-engine-capacity-<class>), the kinds added up, 1 at most. The time in between in which the layer held
 * the game back counts as idle by the rest. A file that cannot be read or has no such figures counts as none. */
static const char *gpu_root = "/proc/self";   /* the tests' files instead */

static struct gcls *
gcls_of(struct gcls *c, unsigned *n, const char *name, size_t len)
{
   for (unsigned i = 0; i < *n; i++)
      if (strlen(c[i].name) == len && !memcmp(c[i].name, name, len))
         return &c[i];
   if (*n == GPU_CLS || len >= sizeof(c[0].name))
      return NULL;
   struct gcls *k = &c[(*n)++];
   memset(k, 0, sizeof(*k));
   memcpy(k->name, name, len);
   return k;
}

/* one fdinfo: whether it is a DRM client's; its id; the figures of its render and compute engines */
static bool
gpu_parse(const char *buf, uint64_t *id, struct gcls *c, unsigned *n)
{
   static const char *const kinds[] = { "rcs", "ccs", "render", "compute" };
   static const char *const keys[] = { "drm-cycles-", "drm-total-cycles-", "drm-engine-capacity-", "drm-engine-" };
   bool drm = false;
   *id = 0;
   *n = 0;
   for (const char *l = buf; *l;) {
      const char *e = strchr(l, '\n');
      const size_t len = e ? (size_t)(e - l) : strlen(l);
      const char *colon = memchr(l, ':', len);
      if (colon) {
         const size_t klen = (size_t)(colon - l);
         const uint64_t v = strtoull(colon + 1, NULL, 10);
         if (klen == 10 && !memcmp(l, "drm-driver", 10))
            drm = true;
         else if (klen == 13 && !memcmp(l, "drm-client-id", 13))
            *id = v;
         for (unsigned k = 0; k < 4; k++) {
            const size_t kl = strlen(keys[k]);
            if (klen <= kl || memcmp(l, keys[k], kl))
               continue;
            bool want = false;
            for (unsigned w = 0; w < 4; w++)
               want |= strlen(kinds[w]) == klen - kl && !memcmp(l + kl, kinds[w], klen - kl);
            struct gcls *x = want ? gcls_of(c, n, l + kl, klen - kl) : NULL;
            if (x && k == 0)
               x->busy = v;
            else if (x && k == 1)
               x->total = v;
            else if (x && k == 2)
               x->cap = (unsigned)v;
            else if (x)
               x->busy = v;   /* drm-engine-<class>: <ns> ns */
            break;
         }
      }
      l = e ? e + 1 : l + len;
   }
   return drm;
}

static bool
gpu_read(const char *path, char *buf, size_t n)
{
   const int f = open(path, O_RDONLY | O_CLOEXEC);
   if (f < 0)
      return false;
   size_t k = 0;
   ssize_t r;
   while (k + 1 < n && (r = read(f, buf + k, n - 1 - k)) > 0)
      k += (size_t)r;
   close(f);
   buf[k] = 0;
   return k > 0;
}

/* the DRM clients of the process: one file of each (the sampler thread's own list) */
static void
gpu_scan(struct gpu *g)
{
   char path[600], link[64], buf[8192];
   uint64_t keys[GPU_FDS];
   g->nfd = 0;
   snprintf(path, sizeof(path), "%s/fd", gpu_root);
   DIR *d = opendir(path);
   if (!d)
      return;
   const struct dirent *e;
   for (unsigned seen = 0; g->nfd < GPU_FDS && seen < 100000 && (e = readdir(d)); seen++) {
      if (e->d_name[0] < '0' || e->d_name[0] > '9')
         continue;
      const ssize_t k = readlinkat(dirfd(d), e->d_name, link, sizeof(link) - 1);
      if (k <= 9)
         continue;
      link[k] = 0;
      if (memcmp(link, "/dev/dri/", 9))
         continue;
      snprintf(path, sizeof(path), "%s/fdinfo/%s", gpu_root, e->d_name);
      uint64_t id;
      unsigned n;
      struct gcls c[GPU_CLS];
      if (!gpu_read(path, buf, sizeof(buf)) || !gpu_parse(buf, &id, c, &n) || !n)
         continue;
      /* a client's id is its own within a device: the node's number goes with it */
      const char *m = link + k;
      while (m > link && m[-1] >= '0' && m[-1] <= '9')
         m--;
      const uint64_t key = id << 16 | (strtoull(m, NULL, 10) & 0xffff);
      bool dup = false;
      for (unsigned i = 0; i < g->nfd; i++)
         dup |= keys[i] == key;
      if (dup)
         continue;
      keys[g->nfd] = key;
      g->fd[g->nfd++] = (int)strtol(e->d_name, NULL, 10);
   }
   closedir(d);
}

static bool
gpu_sample(const struct gpu *g, struct gsample *s)
{
   char path[600], buf[8192];
   memset(s, 0, sizeof(*s));
   for (unsigned i = 0; i < g->nfd; i++) {
      snprintf(path, sizeof(path), "%s/fdinfo/%d", gpu_root, g->fd[i]);
      uint64_t id;
      unsigned n;
      struct gcls c[GPU_CLS];
      if (!gpu_read(path, buf, sizeof(buf)) || !gpu_parse(buf, &id, c, &n) || !n)
         return false;   /* closed, or another file under that number now: found again */
      s->sig = s->sig * 1000003 + id + 1;
      for (unsigned k = 0; k < n; k++) {
         struct gcls *x = gcls_of(s->c, &s->n, c[k].name, strlen(c[k].name));
         if (!x)
            continue;
         x->busy += c[k].busy;
         x->total = c[k].total > x->total ? c[k].total : x->total;
         x->cap = c[k].cap > x->cap ? c[k].cap : x->cap;
      }
   }
   return s->n > 0;
}

/* the busy share between two samples (-1: no figures) */
static double
gpu_busy(const struct gsample *a, const struct gsample *b)
{
   if (a->sig != b->sig || b->t <= a->t)
      return -1;
   double busy = 0;
   bool any = false;
   for (unsigned i = 0; i < b->n; i++) {
      const struct gcls *y = &b->c[i], *x = NULL;
      for (unsigned k = 0; k < a->n; k++)
         if (!strcmp(a->c[k].name, y->name))
            x = &a->c[k];
      if (!x || y->busy < x->busy || (y->total && y->total <= x->total))
         continue;
      const double f = (double)(y->busy - x->busy) / (y->total ? (double)(y->total - x->total) : (double)(b->t - a->t));
      busy += f / (y->cap > 1 ? y->cap : 1);
      any = true;
   }
   return !any ? -1 : busy > 1 ? 1 : busy;
}

/* g->m held: a sample (NULL: none could be read) into the totals */
static void
gpu_account(struct gpu *g, const struct gsample *s)
{
   if (!s) {
      g->have = false;
      g->rescan = true;
      return;
   }
   const uint64_t I = g->hb_int + (g->hb_n && s->t > g->hb_since ? s->t - g->hb_since : 0);
   if (g->have) {
      const double b = gpu_busy(&g->prev, s);
      const uint64_t dt = s->t - g->prev.t, dI = I > g->prev_int ? I - g->prev_int : 0;
      g->tot.held += dI;
      if (b >= 0) {
         g->tot.busy += (uint64_t)(b * (double)dt);
         g->tot.span += dt;
         g->tot.idle += (uint64_t)((1 - b) * (double)dI);
      } else {
         g->tot.unk += dI;
      }
   }
   g->prev = *s;
   g->prev_int = I;
   g->have = true;
}

static void *
gpu_main(void *arg)
{
   struct gpu *g = arg;
   pthread_mutex_lock(&g->m);
   for (;;) {
      /* a request, or a second since the last read; then 2 ms after the last read at least (the requests until then
       * are one) */
      struct timespec ts;
      abs_ts(&ts, g->last_read + 1000 * MS);
      while (!g->quit && !g->req && pthread_cond_timedwait(&g->cv, &g->m, &ts) != ETIMEDOUT)
         ;
      abs_ts(&ts, g->last_read + 2 * MS);
      while (!g->quit && now_ns() < g->last_read + 2 * MS && pthread_cond_timedwait(&g->cv, &g->m, &ts) != ETIMEDOUT)
         ;
      if (g->quit)
         break;
      g->req = false;
      pthread_mutex_unlock(&g->m);
      const uint64_t t0 = now_ns();
      /* the clients again every 10 s, and 2 s after a file could not be read */
      if (t0 - g->scanned >= 10000 * MS || (g->rescan && t0 - g->scanned >= 2000 * MS)) {
         gpu_scan(g);
         g->scanned = t0;
         g->rescan = false;
      }
      const uint64_t t1 = now_ns();
      struct gsample s;
      const bool ok = gpu_sample(g, &s);
      const uint64_t t2 = now_ns();
      s.t = t1 + (t2 - t1) / 2;
      pthread_mutex_lock(&g->m);
      g->last_read = t2;
      g->tot.reads++;
      g->tot.read_ns += t2 - t0;
      gpu_account(g, ok ? &s : NULL);
   }
   pthread_mutex_unlock(&g->m);
   return NULL;
}

/* the layer starts (enter) or stops holding the game back (an acquire or a Present waits for an image it holds made) */
static void
hb_mark(struct xpace *p, bool enter, uint64_t t)
{
   struct gpu *g = &p->gpu;
   if (!g->on)
      return;
   pthread_mutex_lock(&g->m);
   if (enter ? g->hb_n++ == 0 : g->hb_n && --g->hb_n == 0) {
      if (enter)
         g->hb_since = t;
      else
         g->hb_int += t > g->hb_since ? t - g->hb_since : 0;
      g->req = true;
      pthread_cond_signal(&g->cv);
   }
   pthread_mutex_unlock(&g->m);
}

static struct gtot
gpu_tot(struct xpace *p)
{
   struct gtot t = { 0 };
   if (p->gpu.on) {
      pthread_mutex_lock(&p->gpu.m);
      t = p->gpu.tot;
      pthread_mutex_unlock(&p->gpu.m);
   }
   return t;
}

/* the GPU figures between two totals, s seconds apart */
static void
gpu_text(const struct xpace *p, const struct gtot *a, const struct gtot *b, double s, char *out, size_t n)
{
   if (!p->gpu.on || s <= 0) {
      snprintf(out, n, "-");
      return;
   }
   const double span = (double)(b->span - a->span), reads = (double)(b->reads - a->reads);
   const double idle = (double)(b->idle - a->idle) / 1e6 / s, unk = (double)(b->unk - a->unk) / 1e6 / s;
   char busy[16] = "-", more[48] = "";
   if (span > 0)
      snprintf(busy, sizeof(busy), "%.1f%%", 100.0 * (double)(b->busy - a->busy) / span);
   if (unk > 0)
      snprintf(more, sizeof(more), " (%.2f ms/s held back without figures)", unk);
   const double read_us = reads > 0 ? (double)(b->read_ns - a->read_ns) / reads / 1e3 : 0.0;
   snprintf(out, n, "busy %s, idle while held back %.2f ms/s: est. cost %.2f%%%s (fdinfo %.1f reads/s, %.0f us each)",
            busy, idle, idle / 10.0, more, reads / s, read_us);
}

/* ---- the release: the game does not wait for an image the layer holds ---- */
static uint64_t
job_id(const struct pjob *j)
{
   return j->has_id2 ? j->id2 : j->has_id ? j->id : 0;
}

/* p->m held: the layer holds the job jid (index + 1) with its image made: queued, not being presented, not released,
 * the rule on (or the presenter still in its wait) */
static bool
job_held(const struct xpace *p, uint64_t jid)
{
   if (!jid || p->mode != 1 || (!p->active && !p->holding))
      return false;
   const uint64_t k = jid - 1;
   return k >= p->head && k < p->tail && k >= p->rel_to && !(k == p->head && p->presenting) &&
          p->jobs[k % NJOB].watched;
}

/* p->m held: the images of s the layer holds made */
static unsigned
held_made(const struct xpace *p, const struct psw *s)
{
   unsigned n = 0;
   for (uint64_t k = p->head; k < p->tail; k++)
      n += p->jobs[k % NJOB].s == s && job_held(p, k + 1);
   return n;
}

/* p->m held: the queued presents whose images are made go out at once, in order (with any present before one of them;
 * those after the last made one stay and are paced from there); one: only up to the oldest made image of s. How many
 * (0: none was held made) */
static unsigned
release_now(struct xpace *p, const struct psw *s, bool one)
{
   uint64_t from = p->head + (p->presenting ? 1 : 0), to = 0;
   if (from < p->rel_to)
      from = p->rel_to;
   for (uint64_t k = from; k < p->tail && p->mode == 1; k++)
      if (p->jobs[k % NJOB].watched && (!one || p->jobs[k % NJOB].s == s)) {
         to = k + 1;
         if (one)
            break;
      }
   if (to <= from)
      return 0;
   const unsigned n = (unsigned)(to - from);
   p->rel_to = to;
   COST(p, rel_img, n);
   pthread_cond_broadcast(&p->cv);
   pthread_cond_signal(&p->rcv);
   return n;
}

/* p->m held: the game waits for an image of s that the layer holds made (pw: a Present at its frame latency; else an
 * acquire): release, or count the release there would have been (XMX_LAYER_PACE_RELEASE: at the frame latency only
 * with 2). Once for each wait. */
static void
release_for(struct xpace *p, struct psw *s, bool pw)
{
   if (pw ? p->release < 2 : !p->release) {
      if (pw)
         COST(p, due_pw, 1);
      else
         COST(p, due_acq, 1);
      return;
   }
   if (!release_now(p, s, !pw && p->release_one))
      return;
   if (pw) {
      COST(p, rel_pw, 1);
      s->rel_id = s->blk_id;
   } else {
      COST(p, rel_acq, 1);
   }
}

/* p->m held: the time the layer holds the game back: a Present of s at its frame latency (the present it waits for is
 * held made), an acquire of s (a made image of s held) */
static void
blk_hold(struct xpace *p, struct psw *s, uint64_t t, bool start)
{
   if (start == (s->hb_from != 0))
      return;
   if (start) {
      s->hb_from = t;
   } else {
      COST(p, blk, (double)(t > s->hb_from ? t - s->hb_from : 0) / 1e6);
      s->hb_from = 0;
   }
   hb_mark(p, start, t);
}

static void
acq_hold(struct xpace *p, struct psw *s, uint64_t t, bool start)
{
   if (start == (s->acq_from != 0))
      return;
   if (start) {
      s->acq_from = t;
   } else {
      COST(p, acq, (double)(t > s->acq_from ? t - s->acq_from : 0) / 1e6);
      s->acq_from = 0;
   }
   hb_mark(p, start, t);
}

/* p->m held: the presents of s finished up to s->done leave the ring; a Present that waited for one returns */
static void
pid_done(struct xpace *p, struct psw *s, uint64_t t)
{
   while (s->npid && s->pid[s->pid0 % NPID] <= s->done)
      s->pid0++, s->npid--;
   if (s->blk_id && s->done >= s->blk_id) {
      blk_hold(p, s, t, false);
      COST(p, flw, (double)(t > s->blk_from ? t - s->blk_from : 0) / 1e6);
      s->blk_id = 0;
   }
}

/* p->m held: a present of s with the id `id` (0: none) is called; jid: its job (index + 1; 0: passed through). With
 * this one, U presents are unfinished; at the frame latency the Present waits for the oldest (see the header). */
static void
track_call(struct xpace *p, struct psw *s, uint64_t id, uint64_t jid, uint64_t t)
{
   if (!s || !id)
      return;   /* without an id the application waits for the GPU's copy, which a hold does not delay */
   pid_done(p, s, t);
   if (s->blk_id) {
      /* a present while the last one was taken to wait for blk_id: it did not (its frame latency is higher) */
      if (s->rel_id == s->blk_id)
         COST(p, rel_extra, 1);
      blk_hold(p, s, t, false);
      s->blk_id = 0;
   }
   s->rel_id = 0;
   if (s->npid == NPID) {
      /* the application does not wait for these presents: the ids say nothing until it waits again */
      s->pid0++, s->npid--;
      s->waits = 0;
   }
   s->pid[(s->pid0 + s->npid) % NPID] = id;
   s->pjob[(s->pid0 + s->npid) % NPID] = jid;
   s->npid++;
   p->last_sw = s;
   if (!s->waits)
      return;
   if (s->npid > s->lat)
      s->lat = s->npid;
   if (s->npid < (s->lat > p->lat_floor ? s->lat : p->lat_floor))
      return;
   s->blk_id = s->pid[s->pid0 % NPID];
   s->blk_from = t;
   if (job_held(p, s->pjob[s->pid0 % NPID])) {
      blk_hold(p, s, t, true);
      release_for(p, s, true);
   }
}

/* p->m held, the presenter: the head job j's image is made and would be held: does the game wait for it already? */
static void
want_now(struct xpace *p, struct pjob *j, uint64_t t)
{
   struct psw *s = j->s;
   const uint64_t id = job_id(j);
   if (id && s->blk_id == id && !s->hb_from) {
      blk_hold(p, s, t, true);
      release_for(p, s, true);
   }
   if (s->acq_wait && !s->acq_from) {
      acq_hold(p, s, t, true);
      release_for(p, s, false);
   }
}

static void
stretch_reset(struct xpace *p)
{
   p->sc = (struct pcost){ 0 };
   p->g_ab = gpu_tot(p);
}

/* p->m held: what holding the images cost in the A/B stretch that ends (s seconds), for its line; the next starts */
static void
stretch_cost(struct xpace *p, double s, char *out, size_t n)
{
   const struct pcost *c = &p->sc;
   const struct gtot g = gpu_tot(p);
   const unsigned rel = p->release ? c->rel_acq + c->rel_pw : c->due_acq + c->due_pw;
   char est[24] = "-";
   if (p->gpu.on && s > 0)
      snprintf(est, sizeof(est), "%.2f%%", (double)(g.idle - p->g_ab.idle) / 1e6 / s / 10.0);
   char due[48] = "";
   if (p->release == 1)
      snprintf(due, sizeof(due), "; at the frame latency due %u", c->due_pw);
   snprintf(out, n, "; release%s %u (%.2f/s), held back %.2f ms/s, est. cost %s%s", p->release ? "" : " off, due", rel,
            s > 0 ? rel / s : 0.0, s > 0 ? (c->acq + c->blk) / s : 0.0, est, due);
   p->sc = (struct pcost){ 0 };
   p->g_ab = g;
}

/* ---- what the ready times show: images in a row ---- */
/* The time between images, ms, from the times r of the last NHIST ones, oldest first: what NSPAN images in a row took,
 * for each of them; the median over the window, or the last NSPAN where they came faster. One long gap (a hitch, a
 * loading screen) does not change it. In the mean over the window it stayed for 48 images: they were held longer (4x,
 * after a gap of 150 ms: 20 ms on average instead of 4), and images at even intervals passed for frame generation's */
static double
image_time(const uint64_t *r)
{
   const unsigned n = NHIST - NSPAN;
   uint64_t s[NHIST - NSPAN];   /* sorted */
   for (unsigned i = 0; i < n; i++) {
      const uint64_t v = r[i + NSPAN] - r[i];
      unsigned k = i;
      for (; k && s[k - 1] > v; k--)
         s[k] = s[k - 1];
      s[k] = v;
   }
   const uint64_t med = s[n / 2], last = r[NHIST - 1] - r[NHIST - 1 - NSPAN];
   return (double)(last < med ? last : med) / NSPAN / 1e6;
}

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
      if (!p->ab_from) {
         p->ab_from = now;
         stretch_reset(p);
      }
      p->ab_n++;
      if (now - p->ab_from >= p->ab_ns) {
         const double rate = p->ab_n / ((now - p->ab_from) / 1e9);
         char cost[160];
         stretch_cost(p, (now - p->ab_from) / 1e9, cost, sizeof(cost));
         plog(p, "ab: pacing %s for %.1f s: %.2f images/s, %u images%s%s", p->ab_off ? "held off" : "allowed",
              (now - p->ab_from) / 1e9, rate, p->ab_n,
              p->ab_off || p->active ? "" : " (it was not on at the end)", cost);
         p->ab_off = !p->ab_off;
         p->ab_from = now;
         p->ab_n = 0;
      }
   }
   const double per = image_time(r);
   int tiny = 0;
   for (unsigned i = 1; i < NHIST; i++)
      tiny += (double)(r[i] - r[i - 1]) / 1e6 < 0.4 * per;
   const bool ok = per >= 2.0 && per <= 50.0 && tiny * 5 >= (int)(NHIST - 1);
   p->T = per;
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
           p->active ? "ON" : "off", per, tiny, NHIST - 1, why);
}

/* ---- SteamOS's frame limit ---- */
/* the refresh of the display, ns, as DRM has it: the shortest of the active CRTCs (gamescope drives one). 0: not known */
static uint64_t
display_refresh(void)
{
   uint64_t best = 0;
   for (int i = 0; i < 4; i++) {
      char name[24];
      snprintf(name, sizeof(name), "/dev/dri/card%d", i);
      const int fd = open(name, O_RDWR | O_CLOEXEC);
      if (fd < 0)
         continue;
      uint32_t id[16];
      struct drm_mode_card_res res = { .crtc_id_ptr = (uintptr_t)id, .count_crtcs = 16 };
      const int n = ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) ? 0 : res.count_crtcs < 16 ? (int)res.count_crtcs : 16;
      for (int k = 0; k < n; k++) {
         struct drm_mode_crtc c = { .crtc_id = id[k] };
         if (ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c) || !c.mode_valid || !c.mode.clock)
            continue;
         const uint64_t t = (uint64_t)c.mode.htotal * c.mode.vtotal * 1000000ull / c.mode.clock;   /* clock: kHz */
         best = t && (!best || t < best) ? t : best;
      }
      close(fd);
   }
   return best;
}

/* p->m held, the presenter: an image is about to go out while the limit is on: when it may. The slots follow each other
 * without the lateness of a wake-up, else the images would come a little slower than the display takes them */
static uint64_t
limit_slot(struct xpace *p, uint64_t now)
{
   const uint64_t next = p->slot + p->floor;
   p->slot = now < next + p->floor / 4 ? next : now;
   return p->slot;
}

/* While the limit is on (1 in gamescope's file), a game presents in FIFO: gamescope shows its images in turn, and that
 * holds the game at the display's rate. With variable refresh and the limit at that rate it lets two through in one
 * refresh now and then where they come evenly, as the pacing hands them over (gamescope 3.17.2, 144 Hz: CONTROL
 * Resonant made up to 220 images a second, never over 143 without the pacing). So the pacing keeps to the rate itself.
 * The file is read four times a second, the rate every 2 s. */
static uint64_t
limit_floor(struct limit *l, uint64_t now)
{
   if (l->at && now - l->at < 250 * MS)
      return l->floor;
   l->at = now;
   uint32_t on = 0;
   if (l->fd < 0 || pread(l->fd, &on, sizeof(on), 0) != (ssize_t)sizeof(on) || on != 1)
      return l->floor = l->refresh_at = 0;
   if (!l->refresh_at || now - l->refresh_at >= 2000 * MS) {
      l->refresh_at = now;
      l->refresh = display_refresh();
   }
   return l->floor = l->refresh / 1000 * 995;   /* a little less, so that the display's own clock decides */
}

/* ---- a stall: no present call for 5 s (the log) ---- */
/* p->m held, the watcher, about once a second: a loading screen, or a game that hangs. Once until the next present
 * call: what the layer's threads wait for, and how many of the application's threads wait in the layer. Flushed at
 * once: a game that hangs is ended without its buffered lines. */
static void
stall_check(struct xpace *p, uint64_t t)
{
   const uint64_t last = __atomic_load_n(&p->last_call, __ATOMIC_RELAXED);
   if (!p->log || !last || t < last + 5000 * MS || __atomic_load_n(&p->stall_said, __ATOMIC_RELAXED))
      return;
   __atomic_store_n(&p->stall_said, true, __ATOMIC_RELAXED);
   const uint64_t pt = __atomic_load_n(&p->pres_t0, __ATOMIC_RELAXED);
   char pres[64], sw[640] = "";
   if (p->mode != 1)
      snprintf(pres, sizeof(pres), "none (measuring only)");
   else if (pt)
      snprintf(pres, sizeof(pres), "presenting for %.1f s", (double)(t > pt ? t - pt : 0) / 1e9);
   else
      snprintf(pres, sizeof(pres), "%s", p->holding ? "in a hold" : p->head < p->tail ? "about to present" : "idle");
   size_t n = 0;
   for (int i = 0; i < MAXSW && n < sizeof(sw); i++) {
      const struct psw *s = &p->sws[i];
      if (!s->h)
         continue;
      unsigned busy = 0;
      for (uint32_t k = 0; k < s->n; k++)
         busy += s->busy[k];
      char acq[32] = "no";
      if (s->acq_wait)
         snprintf(acq, sizeof(acq), "since %.1f s", s->acq_from ? (double)(t - s->acq_from) / 1e9 : 0.0);
      const int w = snprintf(sw + n, sizeof(sw) - n, "; swap chain %#llx: %u images, %d queued, %u fences out, an "
                             "acquire waiting for a held image %s, a Present at the frame latency waits for %llu, a "
                             "present wait for a held present %llu", (unsigned long long)s->h, s->n, s->pending, busy,
                             acq, (unsigned long long)s->blk_id, (unsigned long long)s->pw_id);
      n += w > 0 ? (size_t)w : 0;
   }
   plog(p, "stall: no present call for %.1f s: queued %llu, made %llu, presented %llu, released up to %llu; rule %s; "
        "presenter %s; the application's threads in the layer: %d acquire, %d present wait, %d waiting for room in "
        "the queue, %d waiting for the presents to go out%s", (double)(t - last) / 1e9, (unsigned long long)p->tail,
        (unsigned long long)p->watch, (unsigned long long)p->head, (unsigned long long)p->rel_to,
        p->active ? "on" : "off", pres, __atomic_load_n(&p->in_acq, __ATOMIC_RELAXED),
        __atomic_load_n(&p->in_pw, __ATOMIC_RELAXED), __atomic_load_n(&p->in_room, __ATOMIC_RELAXED),
        __atomic_load_n(&p->in_flush, __ATOMIC_RELAXED), sw);
   fflush(p->log);
}

/* ---- the watcher: the ready time of every image ---- */
static void *
watcher_main(void *arg)
{
   struct xpace *p = arg;
   pthread_mutex_lock(&p->m);
   for (;;) {
      while (!p->quit && p->watch == p->tail) {
         struct timespec ts;
         abs_ts(&ts, now_ns() + 1000 * MS);
         if (pthread_cond_timedwait(&p->cv, &p->m, &ts) == ETIMEDOUT)
            stall_check(p, now_ns());
      }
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
      const uint64_t floor = limit_floor(&p->lim, now_ns());
      /* until it signals, however long the GPU takes (another program has it, it is reset): the next present of the
       * image waits for that */
      VkResult r;
      for (bool said = false; (r = p->WaitForFences(p->dev, 1, &f, VK_TRUE, 2000 * MS)) == VK_TIMEOUT; said = true) {
         pthread_mutex_lock(&p->m);
         if (!said && p->log) {
            plog(p, "image %u not made after 2 s", j->idx);
            fflush(p->log);
         }
         stall_check(p, now_ns());
         const bool quit = p->quit;
         pthread_mutex_unlock(&p->m);
         if (quit)
            break;
      }
      const uint64_t t = now_ns();
      if (r == VK_SUCCESS)
         p->ResetFences(p->dev, 1, &f);
      pthread_mutex_lock(&p->m);
      if (r != VK_SUCCESS && r != VK_TIMEOUT) {
         plog(p, "fence wait failed: %d (presents of this swap chain pass through from now on)", r);
         if (p->log)
            fflush(p->log);
         if (!j->s->sticky)
            __atomic_store_n(&j->s->sticky, r, __ATOMIC_RELAXED);
         stall_check(p, t);
      }
      if (!floor != !p->floor)
         plog(p, "SteamOS's frame limit %s: %.2f ms between images at the least", floor ? "on" : "off", floor / 1e6);
      p->floor = floor;
      j->ready = t;
      j->watched = true;
      j->s->busy[j->idx] = r != VK_SUCCESS;   /* a fence that failed is not used again */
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
   /* what holding the images cost the application (header) */
   const struct pcost *c = &p->lc;
   const double lw = (double)__atomic_exchange_n(&p->lw_ns, 0, __ATOMIC_RELAXED) / 1e6;
   const double lw_max = (double)__atomic_exchange_n(&p->lw_max, 0, __ATOMIC_RELAXED) / 1e6;
   const unsigned lw_n = __atomic_exchange_n(&p->lw_n, 0, __ATOMIC_RELAXED);
   const unsigned rel = p->release ? c->rel_acq + c->rel_pw : c->due_acq + c->due_pw;
   const struct gtot g = gpu_tot(p);
   const struct psw *ls = p->last_sw;
   char lat[16] = "-", gt[192], due[48] = "";
   if (ls && ls->h && ls->waits)
      snprintf(lat, sizeof(lat), "%u", ls->lat > p->lat_floor ? ls->lat : p->lat_floor);
   if (p->release == 1)
      snprintf(due, sizeof(due), ", at the frame latency due %.1f/s", c->due_pw / s);
   gpu_text(p, &p->g_log, &g, s, gt, sizeof(gt));
   plog(p, "%.1f presents/s (%u paced, %u held, %u holds cut): %.2f ms between images, %d of %d in a row | hold "
        "mean %.2f max %.2f ms | late max %.2f | present call max %.2f, lock wait max %.2f, submit max %.2f | acquire "
        "blocked %.1f ms/s (max %.2f) | ready-present mean %.2f ms | release%s %.1f/s (%u acquire, %u present wait; %u "
        "not needed), %.1f images/s, %.2f ms/s of holds cut%s | held back: acquire %.2f ms/s, present %.2f ms/s (frame "
        "latency %s; Present waited %.1f ms/s); present waits on held images %.2f ms/s | app queue lock wait %.2f ms/s "
        "(max %.2f, %u) | gpu %s", p->l_pres / s, p->l_active, p->l_held, p->l_cut,
        p->T, p->inrow, NHIST - 1, p->l_held ? p->l_hold / p->l_held : 0, p->l_hold_max, p->l_late_max, p->l_call_max,
        p->l_lockw_max, p->l_sub_max, p->l_acq / s, p->l_acq_max, p->l_pres ? p->l_lat / p->l_pres : 0,
        p->release ? "" : " off, due", rel / s, p->release ? c->rel_acq : c->due_acq,
        p->release ? c->rel_pw : c->due_pw, c->rel_extra, c->rel_img / s, c->cut / s, due, c->acq / s, c->blk / s,
        lat, c->flw / s, c->pw / s, lw / s, lw_max, lw_n, gt);
   fflush(p->log);
   p->lc = (struct pcost){ 0 };
   p->g_log = g;
   p->logt = t;
   p->l_pres = p->l_active = p->l_held = p->l_cut = 0;
   p->l_hold = p->l_hold_max = p->l_late_max = p->l_call_max = p->l_lockw_max = p->l_acq = p->l_acq_max = 0;
   p->l_lat = p->l_sub_max = 0;
}

/* ---- the presenter ---- */
/* p->m held: the head job j went out at `out`; what it held back ends with it */
static void
present_done(struct xpace *p, struct pjob *j, uint64_t out)
{
   struct psw *s = j->s;
   const uint64_t id = job_id(j);
   if (id && s->pw_id == id) {
      /* a present wait for it: the part since its image was made */
      const uint64_t from = j->watched && j->ready > s->pw_from ? j->ready : s->pw_from;
      if (out > from)
         COST(p, pw, (double)(out - from) / 1e6);
      s->pw_id = 0;
   }
   if (id && s->blk_id && id >= s->blk_id)
      blk_hold(p, s, out, false);   /* the present a Present waits for is out: the display's part from here */
   __atomic_sub_fetch(&s->pending, 1, __ATOMIC_RELEASE);   /* acquire reads it without p->m */
   p->head++;
   if (s->acq_from && !held_made(p, s))
      acq_hold(p, s, out, false);   /* an acquire waits on, but no longer for an image the layer holds made */
}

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
   __atomic_store_n(&p->pres_t0, t0, __ATOMIC_RELAXED);
   __atomic_add_fetch(&j->s->want, 1, __ATOMIC_SEQ_CST);
   pthread_mutex_lock(&j->s->m);
   __atomic_sub_fetch(&j->s->want, 1, __ATOMIC_SEQ_CST);
   QLOCK(j->q);
   __atomic_store_n(&p->pres_q, j->q, __ATOMIC_RELAXED);
   const uint64_t t1 = now_ns();
   VkResult r = p->QueuePresentKHR(j->qh, &pi);
   __atomic_store_n(&p->pres_q, NULL, __ATOMIC_RELAXED);
   QUNLOCK(j->q);
   pthread_mutex_unlock(&j->s->m);
   __atomic_store_n(&p->pres_t0, 0, __ATOMIC_RELAXED);
   *lockw_ms = (t1 - t0) / 1e6;
   *call_ms = (now_ns() - t1) / 1e6;
   return r == VK_SUCCESS ? res : r;
}

/* from one image to the next, ms: K of the time between images. Where every one of the last NSPAN was to be held for more
 * than 1 ms, the game waits for the held images itself (its Present for the frame latency): it makes them no faster than
 * they go out, and by K alone that gets 3 % faster with every NSPAN images. With every NHIST, as image_time was at first,
 * a game took 5 to 10 s to come back after a drop to half its frame rate, with the GPU idle half the time (Forza Horizon
 * 6, CONTROL Resonant). So the least of those holds goes within a few images: a quarter of it less, half the time between
 * images at most */
static double
pace_step(const struct xpace *p)
{
   double least = p->nheld >= NSPAN ? p->held[0] : 0;
   for (unsigned i = 1; i < NSPAN && least > 1.0; i++)
      least = p->held[i] < least ? p->held[i] : least;
   const double less = least > 1.0 ? (least - 1.0) / 4 : 0;
   return p->K * p->T - (less < 0.5 * p->T ? less : 0.5 * p->T);
}

/* when an image ready at `ready` goes out after one that went out at `prev`: pace_step later, at once (cut) where that
 * is a hold of more than four of the times between images + 2 ms, or 60 ms; note: the hold counts for pace_step */
static uint64_t
pace_target(struct xpace *p, uint64_t prev, uint64_t ready, bool note, bool *cut)
{
   const uint64_t target = prev + (uint64_t)(pace_step(p) * 1e6);
   const double hold = target > ready ? (double)(target - ready) / 1e6 : 0;
   if (note)
      p->held[p->nheld++ % NSPAN] = hold;
   *cut = hold > 4.0 * p->T + 2.0 || hold > 60.0;
   return *cut || target < ready ? ready : target;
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
      uint64_t target = 0, ready = 0, plan = 0;
      bool paced = false, cut = false;
      if (p->active && p->head >= p->rel_to) {
         /* wait for the image to be ready (bounded), then space it from the last present; a release ends either */
         p->holding = true;
         struct timespec ts;
         abs_ts(&ts, j->call + 100 * MS);
         while (!p->quit && !j->watched && p->head >= p->rel_to &&
                pthread_cond_timedwait(&p->cv, &p->m, &ts) != ETIMEDOUT)
            ;
         if (j->watched && p->active && p->head >= p->rel_to) {
            /* at the images' own rate */
            paced = true;
            ready = j->ready;
            target = pace_target(p, p->last_out, ready, true, &cut);
            const uint64_t t = now_ns();
            if (target > t)
               want_now(p, j, t);   /* the game may wait for this image already */
            abs_ts(&ts, target);
            while (!p->quit && p->head >= p->rel_to && now_ns() < target &&
                   pthread_cond_timedwait(&p->rcv, &p->m, &ts) != ETIMEDOUT)
               ;
         }
         p->holding = false;
      } else if (!p->active) {
         p->nheld = 0;
      }
      const bool rel = p->head < p->rel_to;
      if (rel && target > ready) {
         plan = target;   /* released in its wait for its time */
      } else if (rel && p->active && j->watched) {
         /* released before its turn: its time after the last job the release presented, from its ready time */
         bool none;
         plan = pace_target(p, p->rel_plan > p->last_out ? p->rel_plan : p->last_out, j->ready, false, &none);
      }
      if (p->floor) {
         /* the frame limit: released or not */
         const uint64_t from = limit_slot(p, now_ns());
         struct timespec ts;
         abs_ts(&ts, from);
         while (!p->quit && now_ns() < from && pthread_cond_timedwait(&p->rcv, &p->m, &ts) != ETIMEDOUT)
            ;
      }
      p->presenting = true;
      pthread_mutex_unlock(&p->m);
      const uint64_t out = now_ns();
      double call_ms, lockw_ms;
      VkResult r = present_job(p, j, &call_ms, &lockw_ms);
      pthread_mutex_lock(&p->m);
      p->presenting = false;
      p->last_out = out;
      if (rel) {
         if (plan > out)
            COST(p, cut, (double)(plan - out) / 1e6);
         p->rel_plan = plan > out ? plan : out;
      } else {
         p->rel_plan = 0;
      }
      if (r != VK_SUCCESS && !j->s->sticky) {
         __atomic_store_n(&j->s->sticky, r, __ATOMIC_RELAXED);
         plog(p, "deferred present: %d (presents of this swap chain pass through from now on)", r);
      }
      p->l_pres++;
      if (paced) {
         p->l_active++;
         const double hold = (double)(out - ready) / 1e6, late = out > target ? (double)(out - target) / 1e6 : 0;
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
         plog(p, "P %u call %.3f ready %.3f out %.3f%s%s", j->idx, (j->call - p->t0) / 1e6,
              j->watched ? (j->ready - p->t0) / 1e6 : -1.0, (out - p->t0) / 1e6, paced ? " paced" : "",
              rel ? " released" : "");
      log_period(p, out);
      present_done(p, j, out);
      pthread_cond_broadcast(&p->cv);
   }
   pthread_mutex_unlock(&p->m);
   return NULL;
}

/* ---- vkQueuePresentKHR ---- */
/* Not armed: has the time come? Frame generation shows in the calls already: several presents in a row for each
 * rendered frame (a sixth of the last 48 calls less than half the time between calls after the one before, in 8 checks
 * in a row). The rule itself then works on when the images are ready, which the calls do not say. */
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
      uint64_t r[NHIST];   /* chpos is the oldest one now */
      for (unsigned i = 0; i < NHIST; i++)
         r[i] = p->chist[(p->chpos + i) % NHIST];
      const double per = image_time(r);
      int tiny = 0;
      for (unsigned i = 1; i < NHIST; i++)
         tiny += (double)(r[i] - r[i - 1]) / 1e6 < 0.5 * per;
      const bool ok = per >= 2.0 && per <= 50.0 && tiny * 6 >= (int)(NHIST - 1);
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
              "they are deferred from here on", per, tiny, NHIST - 1);
      }
   }
   pthread_mutex_unlock(&p->m);
   return yes;
}

/* the present id of a present to one swap chain (0: none) */
static uint64_t
present_id_of(const VkPresentInfoKHR *pi)
{
   for (const VkBaseInStructure *e = pi->pNext; e && pi->swapchainCount == 1; e = e->pNext) {
      if (e->sType == VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR && ((const VkPresentId2KHR *)(const void *)e)->pPresentIds)
         return ((const VkPresentId2KHR *)(const void *)e)->pPresentIds[0];
      if (e->sType == VK_STRUCTURE_TYPE_PRESENT_ID_KHR && ((const VkPresentIdKHR *)(const void *)e)->pPresentIds)
         return ((const VkPresentIdKHR *)(const void *)e)->pPresentIds[0];
   }
   return 0;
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
   const uint64_t id = n == 1 ? present_id_of(pi) : 0;
   if (id) {
      /* the frame latency is followed here too (it is learnt before the presents are deferred) */
      pthread_mutex_lock(&p->m);
      track_call(p, ss[0], id, 0, now_ns());
      pthread_mutex_unlock(&p->m);
   }
   struct pq *q = pq_of(p, queue);
   for (uint32_t i = 0; i < n; i++)
      pthread_mutex_lock(&ss[i]->m);
   qlock_app(p, q);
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
   const uint64_t was = __atomic_exchange_n(&p->last_call, call, __ATOMIC_RELAXED);
   if (__atomic_exchange_n(&p->stall_said, false, __ATOMIC_RELAXED))
      plog(p, "stall over: a present call again after %.1f s", (double)(call - was) / 1e9);
   struct psw *s = pi->swapchainCount == 1 ? psw_of(p, pi->pSwapchains[0]) : NULL;
   struct pjob j = { .s = s, .call = call };
   const bool sticky = s && __atomic_load_n(&s->sticky, __ATOMIC_RELAXED);
   bool unknown = !s || sticky || pi->waitSemaphoreCount > 16 || pi->pImageIndices[0] >= s->n;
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
      if (!said && s && !sticky) {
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
    * again since, so this is a formality unless the GPU stalls); a full ring waits for the presenter. A fence that
    * failed is never free: this present passes through, as the next ones do */
   __atomic_add_fetch(&p->in_room, 1, __ATOMIC_RELAXED);
   while (!p->quit && !s->sticky && (s->busy[idx] || p->tail - (p->head < p->watch ? p->head : p->watch) >= NJOB))
      pthread_cond_wait(&p->cv, &p->m);
   __atomic_sub_fetch(&p->in_room, 1, __ATOMIC_RELAXED);
   const bool through = s->sticky;
   pthread_mutex_unlock(&p->m);
   if (through)
      return present_through(p, queue, pi);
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
   qlock_app(p, j.q);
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
   track_call(p, s, job_id(&j), p->tail, now_ns());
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
      qlock_app(p, q); \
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
      qlock_app(p, &p->qs[i]);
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
   __atomic_add_fetch(&p->in_acq, 1, __ATOMIC_RELAXED);
   /* while the layer holds a made image of this swap chain the first step does not wait: no image, and the release
    * comes at once */
   pthread_mutex_lock(&p->m);
   bool poll = p->release && held_made(p, s) > 0, waited = false;
   pthread_mutex_unlock(&p->m);
   VkResult r;
   for (;;) {
      const uint64_t t = now_ns();
      const uint64_t left = end > t ? end - t : 0;
      while (__atomic_load_n(&s->want, __ATOMIC_SEQ_CST))
         sleep_until(now_ns() + 20000);
      pthread_mutex_lock(&s->m);
      r = call(ctx, poll ? 0 : left < MS / 2 ? left : MS / 2);
      pthread_mutex_unlock(&s->m);
      poll = false;
      if ((r != VK_TIMEOUT && r != VK_NOT_READY) || now_ns() >= end)
         break;
      /* the application waits for an image: the layer presents what it holds made of this swap chain */
      const uint64_t t1 = now_ns();
      pthread_mutex_lock(&p->m);
      s->acq_wait = waited = true;
      if (!s->acq_from && held_made(p, s)) {
         acq_hold(p, s, t1, true);
         release_for(p, s, false);
      }
      pthread_mutex_unlock(&p->m);
   }
   if (timeout && r == VK_NOT_READY)
      r = VK_TIMEOUT;
   const uint64_t t2 = now_ns();
   const double ms = (t2 - t0) / 1e6;
   if (ms > 0.1 || waited) {
      pthread_mutex_lock(&p->m);
      if (ms > 0.1) {
         p->l_acq += ms;
         if (ms > p->l_acq_max)
            p->l_acq_max = ms;
      }
      if (waited) {
         s->acq_wait = false;
         acq_hold(p, s, t2, false);
      }
      pthread_mutex_unlock(&p->m);
   }
   __atomic_sub_fetch(&p->in_acq, 1, __ATOMIC_RELAXED);
   return r;
}

/* ---- the application's present waits: when a present is finished (the release at the frame latency) ---- */
static void
present_wait_begin(struct xpace *p, VkSwapchainKHR sw, uint64_t id, uint64_t t)
{
   pthread_mutex_lock(&p->m);
   struct psw *s = psw_of(p, sw);
   if (s && id && !s->pw_id && p->mode == 1)
      for (unsigned i = 0; i < s->npid; i++)
         if (s->pid[(s->pid0 + i) % NPID] == id) {
            /* still on the layer's thread: the wait is for the layer's present first */
            const uint64_t jid = s->pjob[(s->pid0 + i) % NPID];
            if (jid && jid - 1 >= p->head && jid - 1 < p->tail) {
               s->pw_id = id;
               s->pw_from = t;
            }
            break;
         }
   pthread_mutex_unlock(&p->m);
}

static void
present_wait_end(struct xpace *p, VkSwapchainKHR sw, uint64_t id, VkResult r, uint64_t t)
{
   pthread_mutex_lock(&p->m);
   struct psw *s = psw_of(p, sw);
   if (s && id) {
      if (s->pw_id == id)
         s->pw_id = 0;
      if (r != VK_TIMEOUT && r != VK_NOT_READY) {
         /* shown (or the swap chain is gone): finished, and every present before it */
         s->done = id > s->done ? id : s->done;
         s->waits += s->waits < UINT32_MAX;
         pid_done(p, s, t);
      }
   }
   pthread_mutex_unlock(&p->m);
}

static VkResult
present_wait(struct xpace *p, VkSwapchainKHR sw, uint64_t id, VkResult (*call)(void *), void *ctx)
{
   present_wait_begin(p, sw, id, now_ns());
   __atomic_add_fetch(&p->in_pw, 1, __ATOMIC_RELAXED);
   const VkResult r = call(ctx);
   __atomic_sub_fetch(&p->in_pw, 1, __ATOMIC_RELAXED);
   present_wait_end(p, sw, id, r, now_ns());
   return r;
}

struct pw1 { struct xpace *p; VkDevice d; VkSwapchainKHR sw; uint64_t id, timeout; };
static VkResult
pw1_call(void *c)
{
   struct pw1 *a = c;
   return a->p->WaitForPresentKHR(a->d, a->sw, a->id, a->timeout);
}
static VKAPI_ATTR VkResult VKAPI_CALL
p_WaitForPresentKHR(VkDevice device, VkSwapchainKHR sw, uint64_t id, uint64_t timeout)
{
   struct xpace *p = pace_of(device);
   struct pw1 a = { p, device, sw, id, timeout };
   return present_wait(p, sw, id, pw1_call, &a);
}

struct pw2 { struct xpace *p; VkDevice d; VkSwapchainKHR sw; const VkPresentWait2InfoKHR *info; };
static VkResult
pw2_call(void *c)
{
   struct pw2 *a = c;
   return a->p->WaitForPresent2KHR(a->d, a->sw, a->info);
}
static VKAPI_ATTR VkResult VKAPI_CALL
p_WaitForPresent2KHR(VkDevice device, VkSwapchainKHR sw, const VkPresentWait2InfoKHR *info)
{
   struct xpace *p = pace_of(device);
   struct pw2 a = { p, device, sw, info };
   return present_wait(p, sw, info ? info->presentId : 0, pw2_call, &a);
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
   /* the frame latency learnt so far: the D3D12 swap chain is the same where vkd3d-proton makes this one anew */
   s->lat = old && old->h && old->lat ? old->lat : p->lat_last;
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
   const uint64_t t = now_ns();
   blk_hold(p, s, t, false);
   acq_hold(p, s, t, false);
   if (s->lat)
      p->lat_last = s->lat;
   if (p->last_sw == s)
      p->last_sw = NULL;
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
   /* the release (header); the frame latency at least: vkd3d-proton's variable as this process got it, or its 3 */
   const char *rl = getenv("XMX_LAYER_PACE_RELEASE");
   p->release = rl && !strcmp(rl, "0") ? 0 : rl && !strcmp(rl, "2") ? 2 : 1;
   const char *ra = getenv("XMX_LAYER_PACE_RELEASE_ALL");
   p->release_one = !(ra && !strcmp(ra, "1"));
   const char *fl = getenv("VKD3D_SWAPCHAIN_LATENCY_FRAMES");
   const long flv = fl ? strtol(fl, NULL, 0) : 0;
   p->lat_floor = flv >= 1 && flv <= 16 ? (unsigned)flv : 3;
   const char *gl = getenv("GAMESCOPE_LIMITER_FILE");
   p->lim.fd = gl && *gl ? open(gl, O_RDONLY | O_CLOEXEC) : -1;
   if (!p->QueueSubmit || !p->QueuePresentKHR || !p->AcquireNextImageKHR || !p->CreateSwapchainKHR ||
       !p->DestroySwapchainKHR || !p->GetSwapchainImagesKHR || !p->WaitForFences || !p->ResetFences) {
      plog(p, "no swap chain on this device: no pacing");
      if (p->lim.fd >= 0)
         close(p->lim.fd);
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
   pthread_cond_init(&p->rcv, &ca);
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
      pthread_condattr_destroy(&ca);
      plog(p, "no threads: no pacing");
      if (p->lim.fd >= 0)
         close(p->lim.fd);
      if (p->log)
         fclose(p->log);
      free(p);
      return NULL;
   }
   p->threads = true;
   pthread_setname_np(p->watcher, "xmx-pace-watch");
   if (p->mode == 1)
      pthread_setname_np(p->presenter, "xmx-pace");
   /* the GPU figures: with the log and XMX_LAYER_PACE_GPU=1 only, from the DRM clients the process has now (and every
    * 10 s again) */
   const char *gv = getenv("XMX_LAYER_PACE_GPU");
   struct gpu *g = &p->gpu;
   if (p->log && gv && !strcmp(gv, "1")) {
      gpu_scan(g);
      g->scanned = now_ns();
      if (g->nfd) {
         pthread_mutex_init(&g->m, NULL);
         pthread_cond_init(&g->cv, &ca);
         g->on = true;   /* before the thread: hb_mark reads it without a lock */
         if (pthread_create(&g->th, NULL, gpu_main, g) == 0) {
            pthread_setname_np(g->th, "xmx-pace-gpu");
         } else {
            g->on = false;
            pthread_cond_destroy(&g->cv);
            pthread_mutex_destroy(&g->m);
         }
      }
      plog(p, "gpu: %s", g->on    ? "the game's GPU busy share from the fdinfo of its DRM clients (render, compute)"
                         : g->nfd ? "no thread: no GPU figures"
                                  : "no DRM client with engine figures in /proc/self/fdinfo: no GPU figures");
   } else if (p->log) {
      plog(p, "gpu: no GPU figures (XMX_LAYER_PACE_GPU=1 reads them from the fdinfo of the DRM clients)");
   }
   pthread_condattr_destroy(&ca);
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
   plog(p, "pacing %s (pid %d), K %.3f, release %s%s, frame latency at least %u",
        p->mode == 1 ? "on" : "measuring only", (int)getpid(), p->K,
        p->release == 2   ? "at an acquire and at the frame latency (XMX_LAYER_PACE_RELEASE=2)"
        : p->release == 1 ? "at an acquire (at the frame latency: XMX_LAYER_PACE_RELEASE=2)"
                          : "off (XMX_LAYER_PACE_RELEASE=0)",
        !p->release      ? ""
        : p->release_one ? ", an acquire's the oldest made image (all: XMX_LAYER_PACE_RELEASE_ALL=1)"
                         : ", an acquire's every made image (XMX_LAYER_PACE_RELEASE_ALL=1)",
        p->lat_floor);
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
   pthread_cond_broadcast(&p->rcv);
   pthread_mutex_unlock(&p->m);
   if (p->threads) {
      pthread_join(p->watcher, NULL);
      if (p->mode == 1)
         pthread_join(p->presenter, NULL);
   }
   if (p->gpu.on) {
      pthread_mutex_lock(&p->gpu.m);
      p->gpu.quit = true;
      pthread_cond_signal(&p->gpu.cv);
      pthread_mutex_unlock(&p->gpu.m);
      pthread_join(p->gpu.th, NULL);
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
   const struct pcost *c = &p->tc;
   char due[48] = "";
   if (p->release == 1)
      snprintf(due, sizeof(due), "; at the frame latency due %u", c->due_pw);
   plog(p, "device gone; in all: release%s %u acquire, %u present wait (%u not needed), %u images, %.0f ms of holds "
        "cut; held back: acquire %.0f ms, present %.0f ms%s", p->release ? "" : " off, due",
        p->release ? c->rel_acq : c->due_acq, p->release ? c->rel_pw : c->due_pw, c->rel_extra, c->rel_img, c->cut,
        c->acq, c->blk, due);
   if (p->lim.fd >= 0)
      close(p->lim.fd);
   if (p->log)
      fclose(p->log);
   if (p->gpu.on) {
      pthread_cond_destroy(&p->gpu.cv);
      pthread_mutex_destroy(&p->gpu.m);
   }
   pthread_cond_destroy(&p->rcv);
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
   /* the present waits only where something reads them (the release at the frame latency, the log's counts): otherwise
    * the application calls the driver's own */
   if (p->release == 2 || p->log) {
      P(WaitForPresentKHR); P(WaitForPresent2KHR);
   }
#undef P
   if (!strcmp(name, "vkReleaseSwapchainImagesKHR") || !strcmp(name, "vkReleaseSwapchainImagesEXT"))
      return p->ReleaseSwapchainImagesKHR || p->ReleaseSwapchainImagesEXT ? (PFN_vkVoidFunction)p_ReleaseSwapchainImagesKHR
                                                                         : NULL;
   return NULL;
}
