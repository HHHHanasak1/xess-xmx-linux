/* test_pace_release.c - the release of XMX_LAYER_PACE (src/pace.c, included): the game never waits for an image the
 * layer holds made. Against a model of vkd3d-proton's swap chain and of a display, in real time (about 40 s):
 *  - the application: the game's Present hands the frame to the queue thread and takes a slot of its frame latency
 *    (L - 1 slots); the queue thread acquires an image (no timeout), sets when the image is made and calls
 *    vkQueuePresentKHR, in FIFO with a present id; the wait thread waits for each present id in turn
 *    (vkWaitForPresentKHR, every other one vkWaitForPresent2KHR; without ids: for the image to be made) and gives a
 *    slot back. Frame generation's two presents of a rendered frame are called together, long before their images are
 *    made (as measured in games);
 *  - the driver: swap chain images; a display that shows one queued present at each refresh (FIFO) or the newest made
 *    one (MAILBOX), and frees the image it showed before (or replaced); present waits end when the present is shown.
 * Scenarios, each with the release on (XMX_LAYER_PACE_RELEASE=2: at an acquire and at the frame latency) and off
 * where it matters, and with the default (1: at an acquire only):
 *  1. fifo: frame latency 3, the second image of a frame held past the next frame's second Present, which waits for it
 *     (U at the frame latency): released at once, the Present's wait for the held image under 1 ms, and the game (busy
 *     18 ms after its last Present) at the frame rate it has with XMX_LAYER_PACE=log (no hold at all); off and the
 *     default: held to its time, the game waits longer in Present and loses frame rate;
 *  2. acquire: MAILBOX, no ids, 3 images: the queue thread's acquire finds none while the layer holds a made one;
 *     released at once, with the default too (one image a release) and with XMX_LAYER_PACE_RELEASE_ALL=1; off: the
 *     acquire waits for the hold;
 *  3. steady: FIFO, frame latency 4, a game slower than the display: no release, none due;
 *  4. ab: scenario 1's images with XMX_LAYER_PACE_AB=1: releases in the allowed stretches only, and the "ab:" lines
 *     keep their form (the parsers' "ab: pacing (allowed|held off) for X s: Y images/s, N images", no "not on" added);
 *  5. teardown: scenario 4's images with the swap chain made anew midway the way vkd3d-proton does it (queue idle, its
 *     wait thread drained while it may wait for a held present, destroyed, made again), at the end the swap chain
 *     destroyed while images are held, then the device; release on and off: no deadlock (a watchdog fails the test
 *     after 60 s).
 * First (hooks): the layer takes the present waits only with XMX_LAYER_PACE_RELEASE=2 or the log, the acquire always.
 * Every scenario: every present reaches the driver once, in order. The timing figures are checked with a wide margin
 * (a loaded machine wakes threads late); a sanitizer build checks the counts only.
 * It prints what it found and returns 1 on a failure. */
#include "../src/pace.c"

#if defined(__SANITIZE_THREAD__) || defined(__SANITIZE_ADDRESS__)
#define SANITIZED 1
#else
#define SANITIZED 0
#endif

#define NIMG 16
#define NSEM 256
#define NFEN 64
#define NQ 64

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAILED: " __VA_ARGS__); printf("\n"); } } while (0)

struct obj { void *disp; };
static void *disp_key = &disp_key;
static struct obj dev_o = { &disp_key }, queue_o = { &disp_key };
#define DEV ((VkDevice)(void *)&dev_o)
#define QUEUE ((VkQueue)(void *)&queue_o)

static void
ms_until(uint64_t t)
{
   sleep_until(t);
}

/* ---- the driver ---- */
static struct {
   pthread_mutex_t m;
   pthread_cond_t cv;
   VkSwapchainKHR sw;
   int n;                       /* images */
   int state[NIMG];             /* 0 free, 1 acquired, 2 queued, 3 shown */
   bool fifo;
   uint64_t vbl;
   struct { int idx; uint64_t id, ready, seq; } q[NQ];
   unsigned qh, qt;
   int shown_img;
   uint64_t shown_id;           /* the highest present id shown */
   uint64_t sem_ready[NSEM], fence_ready[NFEN];
   unsigned nsem, nfence;
   uint64_t ready_at;           /* the next present's image is made then (set by the queue thread) */
   bool quit;
   unsigned presents, out_of_order, double_present;
   uint64_t last_seq;
   pthread_t display;
} D = { .m = PTHREAD_MUTEX_INITIALIZER };

static void *
display_main(void *arg)
{
   (void)arg;
   uint64_t t = now_ns();
   pthread_mutex_lock(&D.m);
   while (!D.quit) {
      const uint64_t now = now_ns();
      int pick = -1;
      for (unsigned i = D.qh; i < D.qt; i++) {
         if (D.q[i % NQ].ready > now)
            break;   /* in order: a later one is not shown before this one is made */
         pick = (int)i;
         if (D.fifo)
            break;
      }
      if (pick >= 0) {
         /* MAILBOX: the ones before it are replaced; FIFO: it is the oldest */
         for (unsigned i = D.qh; i < (unsigned)pick; i++)
            D.state[D.q[i % NQ].idx] = 0;
         if (D.shown_img >= 0)
            D.state[D.shown_img] = 0;
         D.shown_img = D.q[pick % NQ].idx;
         D.state[D.shown_img] = 3;
         if (D.q[pick % NQ].id > D.shown_id)
            D.shown_id = D.q[pick % NQ].id;
         D.qh = (unsigned)pick + 1;
         pthread_cond_broadcast(&D.cv);
      }
      t += D.vbl;
      struct timespec ts;
      abs_ts(&ts, t);
      while (!D.quit && pthread_cond_timedwait(&D.cv, &D.m, &ts) != ETIMEDOUT)
         ;
   }
   pthread_mutex_unlock(&D.m);
   return NULL;
}

static VKAPI_ATTR VkResult VKAPI_CALL
m_QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
   (void)q;
   pthread_mutex_lock(&D.m);
   const uint64_t now = now_ns(), r = D.ready_at > now ? D.ready_at : now;
   for (uint32_t i = 0; i < n; i++)
      for (uint32_t k = 0; k < si[i].signalSemaphoreCount; k++) {
         const uintptr_t h = (uintptr_t)si[i].pSignalSemaphores[k];
         if (h >= 0x100 && h < 0x100 + NSEM)
            D.sem_ready[h - 0x100] = r;
      }
   if (f && (uintptr_t)f < NFEN)
      D.fence_ready[(uintptr_t)f] = r;
   pthread_mutex_unlock(&D.m);
   return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_QueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2 *si, VkFence f)
{
   (void)q, (void)n, (void)si, (void)f;
   return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_QueueBindSparse(VkQueue q, uint32_t n, const VkBindSparseInfo *b, VkFence f)
{
   (void)q, (void)n, (void)b, (void)f;
   return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL m_QueueWaitIdle(VkQueue q) { (void)q; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL m_DeviceWaitIdle(VkDevice d) { (void)d; return VK_SUCCESS; }

static VKAPI_ATTR VkResult VKAPI_CALL
m_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *pi)
{
   (void)q;
   uint64_t id = 0, seq = 0;
   for (const VkBaseInStructure *e = pi->pNext; e; e = e->pNext) {
      if (e->sType == VK_STRUCTURE_TYPE_PRESENT_ID_KHR)
         id = ((const VkPresentIdKHR *)(const void *)e)->pPresentIds[0];
      if (e->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR)
         seq = (uintptr_t)((const VkSwapchainPresentFenceInfoKHR *)(const void *)e)->pFences[0];
   }
   pthread_mutex_lock(&D.m);
   const uintptr_t h = (uintptr_t)pi->pWaitSemaphores[0];
   const uint64_t ready = h >= 0x100 && h < 0x100 + NSEM ? D.sem_ready[h - 0x100] : D.ready_at;
   const int idx = (int)pi->pImageIndices[0];
   D.double_present += D.state[idx] != 1;
   D.state[idx] = 2;
   D.q[D.qt % NQ].idx = idx;
   D.q[D.qt % NQ].id = id;
   D.q[D.qt % NQ].ready = ready;
   D.q[D.qt % NQ].seq = seq;
   D.qt++;
   D.out_of_order += seq != D.last_seq + 1;
   D.last_seq = seq;
   D.presents++;
   pthread_mutex_unlock(&D.m);
   if (pi->pResults)
      pi->pResults[0] = VK_SUCCESS;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
m_AcquireNextImageKHR(VkDevice d, VkSwapchainKHR sw, uint64_t timeout, VkSemaphore s, VkFence f, uint32_t *idx)
{
   (void)d, (void)sw, (void)s, (void)f;
   pthread_mutex_lock(&D.m);
   const uint64_t t0 = now_ns(), end = timeout > UINT64_MAX - t0 ? UINT64_MAX : t0 + timeout;
   for (;;) {
      for (int i = 0; i < D.n; i++)
         if (!D.state[i]) {
            D.state[i] = 1;
            *idx = (uint32_t)i;
            pthread_mutex_unlock(&D.m);
            return VK_SUCCESS;
         }
      if (!timeout || D.quit) {
         pthread_mutex_unlock(&D.m);
         return VK_NOT_READY;
      }
      if (now_ns() >= end) {
         pthread_mutex_unlock(&D.m);
         return VK_TIMEOUT;
      }
      struct timespec ts;
      abs_ts(&ts, end);
      pthread_cond_timedwait(&D.cv, &D.m, &ts);
   }
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_AcquireNextImage2KHR(VkDevice d, const VkAcquireNextImageInfoKHR *i, uint32_t *idx)
{
   return m_AcquireNextImageKHR(d, i->swapchain, i->timeout, i->semaphore, i->fence, idx);
}

static VKAPI_ATTR VkResult VKAPI_CALL
m_WaitForPresentKHR(VkDevice d, VkSwapchainKHR sw, uint64_t id, uint64_t timeout)
{
   (void)d, (void)sw;
   pthread_mutex_lock(&D.m);
   const uint64_t t0 = now_ns(), end = timeout > UINT64_MAX - t0 ? UINT64_MAX : t0 + timeout;
   VkResult r = VK_SUCCESS;
   while (D.shown_id < id && !D.quit) {
      if (now_ns() >= end) {
         r = VK_TIMEOUT;
         break;
      }
      struct timespec ts;
      abs_ts(&ts, end);
      pthread_cond_timedwait(&D.cv, &D.m, &ts);
   }
   pthread_mutex_unlock(&D.m);
   return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_WaitForPresent2KHR(VkDevice d, VkSwapchainKHR sw, const VkPresentWait2InfoKHR *i)
{
   return m_WaitForPresentKHR(d, sw, i->presentId, i->timeout);
}

static VKAPI_ATTR VkResult VKAPI_CALL
m_CreateSwapchainKHR(VkDevice d, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *a,
                     VkSwapchainKHR *out)
{
   (void)d, (void)a;
   pthread_mutex_lock(&D.m);
   D.n = (int)ci->minImageCount;
   for (int i = 0; i < NIMG; i++)
      D.state[i] = 0;
   D.qh = D.qt = 0;
   D.shown_img = -1;
   D.sw = (VkSwapchainKHR)(uintptr_t)((uintptr_t)D.sw + 0x1000);
   *out = D.sw;
   pthread_mutex_unlock(&D.m);
   return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL
m_DestroySwapchainKHR(VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks *a)
{
   (void)d, (void)s, (void)a;
   pthread_mutex_lock(&D.m);
   /* what was queued counts as shown: the present waits end */
   for (unsigned i = D.qh; i < D.qt; i++)
      D.shown_id = D.q[i % NQ].id > D.shown_id ? D.q[i % NQ].id : D.shown_id;
   D.qh = D.qt;
   pthread_cond_broadcast(&D.cv);
   pthread_mutex_unlock(&D.m);
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_GetSwapchainImagesKHR(VkDevice d, VkSwapchainKHR s, uint32_t *n, VkImage *im)
{
   (void)d, (void)s, (void)im;
   pthread_mutex_lock(&D.m);
   *n = (uint32_t)D.n;
   pthread_mutex_unlock(&D.m);
   return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL
m_SetHdrMetadataEXT(VkDevice d, uint32_t n, const VkSwapchainKHR *s, const VkHdrMetadataEXT *m)
{
   (void)d, (void)n, (void)s, (void)m;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_ReleaseSwapchainImagesKHR(VkDevice d, const VkReleaseSwapchainImagesInfoKHR *r)
{
   (void)d, (void)r;
   return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_CreateSemaphore(VkDevice d, const VkSemaphoreCreateInfo *ci, const VkAllocationCallbacks *a, VkSemaphore *out)
{
   (void)d, (void)ci, (void)a;
   pthread_mutex_lock(&D.m);
   const unsigned k = D.nsem++ % NSEM;
   pthread_mutex_unlock(&D.m);
   *out = (VkSemaphore)(uintptr_t)(0x100 + k);
   return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL
m_DestroySemaphore(VkDevice d, VkSemaphore s, const VkAllocationCallbacks *a)
{
   (void)d, (void)s, (void)a;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_CreateFence(VkDevice d, const VkFenceCreateInfo *ci, const VkAllocationCallbacks *a, VkFence *out)
{
   (void)d, (void)ci, (void)a;
   pthread_mutex_lock(&D.m);
   const unsigned k = 1 + D.nfence++ % (NFEN - 1);
   D.fence_ready[k] = 0;
   pthread_mutex_unlock(&D.m);
   *out = (VkFence)(uintptr_t)k;
   return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL
m_DestroyFence(VkDevice d, VkFence f, const VkAllocationCallbacks *a)
{
   (void)d, (void)f, (void)a;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_WaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout)
{
   (void)d, (void)n, (void)all;
   const uint64_t end = now_ns() + timeout;
   for (;;) {
      pthread_mutex_lock(&D.m);
      const uint64_t r = D.fence_ready[(uintptr_t)f[0] % NFEN];
      pthread_mutex_unlock(&D.m);
      const uint64_t t = now_ns();
      if (r && r <= t)
         return VK_SUCCESS;
      if (t >= end)
         return VK_TIMEOUT;
      ms_until(r && r < end ? r : t + MS / 5 < end ? t + MS / 5 : end);
   }
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_ResetFences(VkDevice d, uint32_t n, const VkFence *f)
{
   (void)d, (void)n;
   pthread_mutex_lock(&D.m);
   D.fence_ready[(uintptr_t)f[0] % NFEN] = 0;
   pthread_mutex_unlock(&D.m);
   return VK_SUCCESS;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
m_gdpa(VkDevice d, const char *name)
{
   (void)d;
#define F(n) if (!strcmp(name, "vk" #n)) return (PFN_vkVoidFunction)m_##n
   F(QueueSubmit); F(QueueSubmit2); F(QueueBindSparse); F(QueueWaitIdle); F(DeviceWaitIdle); F(QueuePresentKHR);
   F(AcquireNextImageKHR); F(AcquireNextImage2KHR); F(CreateSwapchainKHR); F(DestroySwapchainKHR);
   F(GetSwapchainImagesKHR); F(SetHdrMetadataEXT); F(ReleaseSwapchainImagesKHR); F(CreateSemaphore);
   F(DestroySemaphore); F(CreateFence); F(DestroyFence); F(WaitForFences); F(ResetFences); F(WaitForPresentKHR);
   F(WaitForPresent2KHR);
#undef F
   return NULL;
}

/* ---- the application: vkd3d-proton's swap chain in small ---- */
struct scen {
   const char *name;
   bool fifo, ids;              /* FIFO with present ids and present waits; else MAILBOX, the waits for the GPU */
   int L, images, extra;        /* frame latency; minImageCount; XMX_LAYER_PACE_IMAGES */
   double vbl, P, C;            /* ms: refresh; frame; the game's time from its last Present to the next frame */
   double call[2], made[2];     /* ms after the frame's start: the two presents called, their images made */
   double secs, warm;           /* how long; the first part (pacing comes on) left out of the figures */
   const char *ab;              /* XMX_LAYER_PACE_AB */
   bool recreate;
};

static struct {
   pthread_mutex_t m;
   pthread_cond_t cv;
   const struct scen *sc;
   struct xpace *p;
   PFN_vkAcquireNextImageKHR acquire;
   PFN_vkWaitForPresentKHR wait;
   PFN_vkWaitForPresent2KHR wait2;
   PFN_vkCreateSwapchainKHR create;
   PFN_vkDestroySwapchainKHR destroy;
   PFN_vkQueueWaitIdle wait_idle;
   VkSwapchainKHR sw;
   int slots;
   uint64_t req[1024];          /* Present -> queue thread: when the image is made */
   unsigned rh, rt;
   uint64_t wid[1024], wmade[1024];   /* queue thread -> wait thread */
   unsigned wh, wt;
   bool skip, quit, wquit, recreate_now;
   uint64_t next_id, seq, measure_from;
   double blocked_ms;           /* the game in Present for a slot, after the first part */
   unsigned presents, frames, recreated, wait2_used;
   pthread_t queue_t, wait_t;
} A = { .m = PTHREAD_MUTEX_INITIALIZER };

static void
present_d3d12(uint64_t made)
{
   pthread_mutex_lock(&A.m);
   A.req[A.rt++ % 1024] = made;
   pthread_cond_broadcast(&A.cv);
   const uint64_t t0 = now_ns();
   while (!A.slots && !A.quit)
      pthread_cond_wait(&A.cv, &A.m);
   if (A.slots)
      A.slots--;
   const uint64_t t1 = now_ns();
   if (t0 >= A.measure_from)
      A.blocked_ms += (t1 - t0) / 1e6;
   A.presents++;
   pthread_mutex_unlock(&A.m);
}

static void
make_swapchain(void)
{
   const VkSwapchainCreateInfoKHR ci = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                         .minImageCount = (uint32_t)A.sc->images, .imageExtent = { 1920, 1200 },
                                         .presentMode = A.sc->fifo ? VK_PRESENT_MODE_FIFO_KHR
                                                                   : VK_PRESENT_MODE_MAILBOX_KHR };
   VkSwapchainKHR sw = VK_NULL_HANDLE;
   CHECK(A.create(DEV, &ci, NULL, &sw) == VK_SUCCESS, "%s: swap chain", A.sc->name);
   pthread_mutex_lock(&A.m);
   A.sw = sw;
   pthread_mutex_unlock(&A.m);
}

/* vkd3d-proton's swap chain made anew in its queue thread: queue idle, the wait thread drained (it may wait for a
 * present the layer holds), destroyed, made again */
static void
recreate(void)
{
   CHECK(A.wait_idle(QUEUE) == VK_SUCCESS, "queue idle");
   pthread_mutex_lock(&A.m);
   A.skip = true;
   while (A.wh != A.wt)
      pthread_cond_wait(&A.cv, &A.m);
   A.skip = false;
   const VkSwapchainKHR old = A.sw;
   pthread_mutex_unlock(&A.m);
   A.destroy(DEV, old, NULL);
   make_swapchain();
   pthread_mutex_lock(&A.m);
   A.next_id = 0;   /* vkd3d-proton starts its ids again with the Vulkan swap chain (from its present count) */
   A.recreated++;
   pthread_mutex_unlock(&A.m);
}

static void *
queue_main(void *arg)
{
   (void)arg;
   uint64_t count = 0;
   pthread_mutex_lock(&A.m);
   for (;;) {
      while (!A.quit && A.rh == A.rt && !A.recreate_now)
         pthread_cond_wait(&A.cv, &A.m);
      if (A.recreate_now) {
         A.recreate_now = false;
         pthread_mutex_unlock(&A.m);
         recreate();
         pthread_mutex_lock(&A.m);
         continue;
      }
      if (A.rh == A.rt)
         break;   /* quit and nothing left */
      const uint64_t made = A.req[A.rh++ % 1024];
      count++;
      const uint64_t id = A.sc->ids ? (A.next_id = A.next_id + 1 > count ? A.next_id + 1 : count) : 0;
      const uint64_t seq = ++A.seq;
      const VkSwapchainKHR sw = A.sw;
      pthread_mutex_unlock(&A.m);
      uint32_t idx = 0;
      CHECK(A.acquire(DEV, sw, UINT64_MAX, VK_NULL_HANDLE, VK_NULL_HANDLE, &idx) == VK_SUCCESS, "acquire");
      pthread_mutex_lock(&D.m);
      D.ready_at = made;
      pthread_mutex_unlock(&D.m);
      const VkSemaphore wait = (VkSemaphore)(uintptr_t)0x900;
      const VkFence pf = (VkFence)(uintptr_t)seq;
      VkSwapchainPresentFenceInfoKHR f = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR,
                                           .swapchainCount = 1, .pFences = &pf };
      VkPresentIdKHR pid = { .sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR, .pNext = &f, .swapchainCount = 1,
                             .pPresentIds = &id };
      VkResult res = VK_NOT_READY;
      const void *next = id ? (const void *)&pid : (const void *)&f;
      const VkPresentInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = next, .waitSemaphoreCount = 1,
                                    .pWaitSemaphores = &wait, .swapchainCount = 1, .pSwapchains = &sw,
                                    .pImageIndices = &idx, .pResults = &res };
      CHECK(xpace_present(A.p, QUEUE, &pi) == VK_SUCCESS && res == VK_SUCCESS, "present");
      pthread_mutex_lock(&A.m);
      A.wid[A.wt % 1024] = id;
      A.wmade[A.wt % 1024] = made;
      A.wt++;
      pthread_cond_broadcast(&A.cv);
   }
   pthread_mutex_unlock(&A.m);
   return NULL;
}

static void *
wait_main(void *arg)
{
   (void)arg;
   pthread_mutex_lock(&A.m);
   for (;;) {
      while (!A.wquit && A.wh == A.wt)
         pthread_cond_wait(&A.cv, &A.m);
      if (A.wh == A.wt)
         break;
      const uint64_t id = A.wid[A.wh % 1024], made = A.wmade[A.wh % 1024];
      const VkSwapchainKHR sw = A.sw;
      const bool skip = A.skip;
      const bool two = A.wh % 2;   /* vkWaitForPresent2KHR every other time */
      pthread_mutex_unlock(&A.m);
      if (id && !skip) {
         if (two && A.wait2) {
            const VkPresentWait2InfoKHR wi = { .sType = VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR, .presentId = id,
                                               .timeout = UINT64_MAX };
            A.wait2(DEV, sw, &wi);
         } else {
            A.wait(DEV, sw, id, UINT64_MAX);
         }
      } else if (!skip) {
         ms_until(made);   /* the GPU's copy */
      }
      pthread_mutex_lock(&A.m);
      A.wait2_used += id && !skip && two && A.wait2;
      A.wh++;
      A.slots++;
      pthread_cond_broadcast(&A.cv);
   }
   pthread_mutex_unlock(&A.m);
   return NULL;
}

/* the watchdog: a scenario that does not end in time is a deadlock */
static volatile int wd_scen;
static void *
watchdog_main(void *arg)
{
   const int me = (int)(intptr_t)arg;
   const uint64_t end = now_ns() + 60000 * MS;
   while (now_ns() < end) {
      ms_until(now_ns() + 100 * MS);
      if (__atomic_load_n(&wd_scen, __ATOMIC_ACQUIRE) != me)
         return NULL;
   }
   printf("FAILED: scenario %d did not end within 60 s (deadlock)\n", me);
   fflush(stdout);
   _exit(1);
}

struct result {
   struct pcost tc;
   double blocked_ms, secs, fps;
   unsigned presents, driver, out_of_order, double_present, paced, recreated, wait2;
   unsigned ab_allowed_rel, ab_off_rel, ab_lines, ab_off_lines, ab_bad;
};

static const char *const hows[] = { "off", "on", "log", "default", "all" };

/* how: 1 release at an acquire and at the frame latency (XMX_LAYER_PACE_RELEASE=2), 0 off, 2 XMX_LAYER_PACE=log (the
 * presents on the caller's thread: no hold at all), 3 the default (at an acquire only, the oldest made image), 4 the
 * default with XMX_LAYER_PACE_RELEASE_ALL=1 */
static struct result
run(const struct scen *sc, int how, const char *dir, int nr)
{
   struct result res;
   memset(&res, 0, sizeof(res));
   char logf[512];
   snprintf(logf, sizeof(logf), "%s/test_pace_release-%s-%s.log", dir, sc->name, hows[how]);
   remove(logf);
   setenv("XMX_LAYER_PACE", how == 2 ? "log" : "1", 1);
   setenv("XMX_LAYER_PACE_LOG", logf, 1);
   if (how == 3 || how == 4)
      unsetenv("XMX_LAYER_PACE_RELEASE");
   else
      setenv("XMX_LAYER_PACE_RELEASE", how == 1 ? "2" : "0", 1);
   if (how == 4)
      setenv("XMX_LAYER_PACE_RELEASE_ALL", "1", 1);
   else
      unsetenv("XMX_LAYER_PACE_RELEASE_ALL");
   unsetenv("XMX_LAYER_PACE_GPU");
   char xi[8];
   snprintf(xi, sizeof(xi), "%d", sc->extra);
   setenv("XMX_LAYER_PACE_IMAGES", xi, 1);
   unsetenv("VKD3D_SWAPCHAIN_LATENCY_FRAMES");
   if (sc->ab)
      setenv("XMX_LAYER_PACE_AB", sc->ab, 1);
   else
      unsetenv("XMX_LAYER_PACE_AB");
   __atomic_store_n(&wd_scen, nr, __ATOMIC_RELEASE);
   pthread_t wd;
   pthread_create(&wd, NULL, watchdog_main, (void *)(intptr_t)nr);
   /* the driver */
   pthread_mutex_lock(&D.m);
   D.fifo = sc->fifo;
   D.vbl = (uint64_t)(sc->vbl * 1e6);
   D.quit = false;
   D.presents = D.out_of_order = D.double_present = 0;
   D.last_seq = 0;
   D.shown_id = 0;
   D.ready_at = 0;
   pthread_mutex_unlock(&D.m);
   pthread_create(&D.display, NULL, display_main, NULL);
   /* the layer */
   struct xpace *p = xpace_create(DEV, m_gdpa);
   CHECK(p, "%s: no pacing object", sc->name);
   if (!p)
      exit(1);
   pthread_mutex_lock(&A.m);
   A.sc = sc;
   A.p = p;
   A.acquire = (PFN_vkAcquireNextImageKHR)xpace_proc(DEV, "vkAcquireNextImageKHR");
   A.wait = (PFN_vkWaitForPresentKHR)xpace_proc(DEV, "vkWaitForPresentKHR");
   A.wait2 = (PFN_vkWaitForPresent2KHR)xpace_proc(DEV, "vkWaitForPresent2KHR");
   A.create = (PFN_vkCreateSwapchainKHR)xpace_proc(DEV, "vkCreateSwapchainKHR");
   A.destroy = (PFN_vkDestroySwapchainKHR)xpace_proc(DEV, "vkDestroySwapchainKHR");
   A.wait_idle = (PFN_vkQueueWaitIdle)xpace_proc(DEV, "vkQueueWaitIdle");
   A.slots = sc->L - 1;
   A.rh = A.rt = A.wh = A.wt = 0;
   A.skip = A.quit = A.wquit = A.recreate_now = false;
   A.next_id = A.seq = 0;
   A.blocked_ms = 0;
   A.presents = A.frames = A.recreated = A.wait2_used = 0;
   pthread_mutex_unlock(&A.m);
   CHECK(A.acquire && A.wait && A.wait2 && A.create && A.destroy && A.wait_idle, "%s: the layer's commands", sc->name);
   make_swapchain();
   const uint64_t t0 = now_ns();
   pthread_mutex_lock(&A.m);
   A.measure_from = t0 + (uint64_t)(sc->warm * 1e9);
   pthread_mutex_unlock(&A.m);
   pthread_create(&A.queue_t, NULL, queue_main, NULL);
   pthread_create(&A.wait_t, NULL, wait_main, NULL);
   /* the game: two presents a frame */
   const uint64_t end = t0 + (uint64_t)(sc->secs * 1e9);
   uint64_t t = t0 + 10 * MS;
   unsigned frames = 0, from_frames = 0;
   bool recreated = false;
   while (t < end) {
      if (t >= A.measure_from && !from_frames)
         from_frames = frames + 1;
      for (int k = 0; k < 2; k++) {
         ms_until(t + (uint64_t)(sc->call[k] * 1e6));
         present_d3d12(t + (uint64_t)(sc->made[k] * 1e6));
      }
      frames++;
      const uint64_t back = now_ns();
      t = t + (uint64_t)(sc->P * 1e6) > back + (uint64_t)(sc->C * 1e6) ? t + (uint64_t)(sc->P * 1e6)
                                                                       : back + (uint64_t)(sc->C * 1e6);
      if (sc->recreate && !recreated && t > t0 + (end - t0) / 2) {
         recreated = true;
         pthread_mutex_lock(&A.m);
         A.recreate_now = true;
         pthread_cond_broadcast(&A.cv);
         pthread_mutex_unlock(&A.m);
      }
   }
   const uint64_t t_end = now_ns();
   /* the end: the queue and wait threads finish what is queued, then the swap chain and the device go */
   pthread_mutex_lock(&A.m);
   A.quit = true;
   pthread_cond_broadcast(&A.cv);
   pthread_mutex_unlock(&A.m);
   pthread_join(A.queue_t, NULL);
   pthread_mutex_lock(&A.m);
   A.wquit = true;
   pthread_cond_broadcast(&A.cv);
   pthread_mutex_unlock(&A.m);
   pthread_join(A.wait_t, NULL);
   pthread_mutex_lock(&A.m);
   res.blocked_ms = A.blocked_ms;
   res.presents = A.presents;
   res.recreated = A.recreated;
   res.wait2 = A.wait2_used;
   const VkSwapchainKHR last = A.sw;
   pthread_mutex_unlock(&A.m);
   /* the device goes while the last images may still be held */
   A.destroy(DEV, last, NULL);
   pthread_mutex_lock(&p->m);
   res.tc = p->tc;
   pthread_mutex_unlock(&p->m);
   xpace_destroy(p);
   pthread_mutex_lock(&D.m);
   D.quit = true;
   pthread_cond_broadcast(&D.cv);
   pthread_mutex_unlock(&D.m);
   pthread_join(D.display, NULL);
   pthread_mutex_lock(&D.m);
   res.driver = D.presents;
   res.out_of_order = D.out_of_order;
   res.double_present = D.double_present;
   pthread_mutex_unlock(&D.m);
   res.secs = (t_end - (A.measure_from < t_end ? A.measure_from : t_end)) / 1e9;
   res.fps = from_frames && res.secs > 0 ? (frames - from_frames + 1) / res.secs : 0;
   __atomic_store_n(&wd_scen, -1, __ATOMIC_RELEASE);
   pthread_join(wd, NULL);
   /* the log: paced presents; the A/B stretches */
   FILE *f = fopen(logf, "r");
   char line[2048];
   while (f && fgets(line, sizeof(line), f)) {
      unsigned pa;
      double lt, r;
      if (sscanf(line, "%lf %lf presents/s (%u paced", &lt, &r, &pa) == 3)
         res.paced += pa;
      const char *x = strstr(line, " ab: pacing ");
      if (x) {
         double s, ips;
         unsigned n, rel;
         res.ab_lines++;
         /* the parsers' form: ab: pacing (allowed|held off) for X s: Y images/s, N images(.*), "not on" in (.*) only
          * where the rule was not on at the end */
         const bool allowed = !strncmp(x + 12, "allowed for ", 12), off = !strncmp(x + 12, "held off for ", 13);
         res.ab_off_lines += off;
         const int k = allowed || off ? sscanf(x + 12 + (allowed ? 12 : 13), "%lf s: %lf images/s, %u images", &s, &ips,
                                               &n) : 0;
         const char *rest = strstr(x, " images");
         rest = rest ? strstr(rest + 1, " images") : NULL;
         res.ab_bad += k != 3 || !rest || strstr(rest, "not on");
         const char *rl = strstr(x, "; release ");
         if (rl && sscanf(rl, "; release %u", &rel) == 1 && allowed)
            res.ab_allowed_rel += rel;
         else if (rl && sscanf(rl, "; release %u", &rel) == 1)
            res.ab_off_rel += rel;
         else
            res.ab_bad++;
      }
   }
   if (f)
      fclose(f);
   return res;
}

static void
show(const struct scen *sc, int how, const struct result *r)
{
   const struct pcost *c = &r->tc;
   printf("test_pace_release: %s, release %s: %.1f frames/s, the game waited in Present %.1f ms/s; releases %u "
          "(acquire %u, present wait %u, %u not needed) of %u images, due %u / %u; held back: acquire %.1f ms in %u, "
          "present %.1f ms in %u; %u presents, %u at the driver, %u out of order, %u paced\n", sc->name,
          how == 2 ? "- (XMX_LAYER_PACE=log, no hold)" : hows[how], r->fps,
          r->secs > 0 ? r->blocked_ms / r->secs : 0, c->rel_acq + c->rel_pw, c->rel_acq, c->rel_pw, c->rel_extra,
          c->rel_img, c->due_acq, c->due_pw, c->acq, c->rel_acq + c->due_acq, c->blk, c->rel_pw + c->due_pw,
          r->presents, r->driver, r->out_of_order, r->paced);
}

static void
common(const struct scen *sc, const struct result *r)
{
   CHECK(r->driver == r->presents && !r->out_of_order && !r->double_present,
         "%s: %u presents, %u at the driver, %u out of order, %u of an image not acquired", sc->name, r->presents,
         r->driver, r->out_of_order, r->double_present);
   CHECK(r->paced > 50, "%s: the pacing did not come on (%u paced)", sc->name, r->paced);
}

/* the present waits are the layer's only with XMX_LAYER_PACE_RELEASE=2 or the log; the acquire always */
static void
hooks(const char *dir)
{
   static const struct { const char *rel; bool log, want; } c[] = {
      { NULL, false, false }, { "1", false, false }, { "0", false, false }, { "2", false, true }, { NULL, true, true },
   };
   char logf[512];
   snprintf(logf, sizeof(logf), "%s/test_pace_release-hooks.log", dir);
   setenv("XMX_LAYER_PACE", "1", 1);
   unsetenv("XMX_LAYER_PACE_RELEASE_ALL");
   unsetenv("XMX_LAYER_PACE_GPU");
   unsetenv("XMX_LAYER_PACE_AB");
   for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
      if (c[i].rel)
         setenv("XMX_LAYER_PACE_RELEASE", c[i].rel, 1);
      else
         unsetenv("XMX_LAYER_PACE_RELEASE");
      if (c[i].log)
         setenv("XMX_LAYER_PACE_LOG", logf, 1);
      else
         unsetenv("XMX_LAYER_PACE_LOG");
      struct xpace *p = xpace_create(DEV, m_gdpa);
      CHECK(p, "hooks: no pacing object");
      if (!p)
         exit(1);
      const bool w1 = xpace_proc(DEV, "vkWaitForPresentKHR"), w2 = xpace_proc(DEV, "vkWaitForPresent2KHR");
      CHECK(w1 == c[i].want && w2 == c[i].want && xpace_proc(DEV, "vkAcquireNextImageKHR"),
            "hooks: present waits %d/%d with XMX_LAYER_PACE_RELEASE=%s%s, want %d", w1, w2, c[i].rel ? c[i].rel : "-",
            c[i].log ? " and the log" : "", c[i].want);
      xpace_destroy(p);
   }
   remove(logf);
   printf("test_pace_release: hooks: present waits only with XMX_LAYER_PACE_RELEASE=2 or the log\n");
}

int
main(int argc, char **argv)
{
   const char *dir = argc > 1 ? argv[1] : ".";
   const char *only = argc > 2 ? argv[2] : NULL;
   if (!only || !strcmp(only, "hooks"))
      hooks(dir);
   pthread_cond_init(&D.cv, NULL);
   pthread_cond_init(&A.cv, NULL);
   /* 1: frame latency 3; a frame every 20 ms at most, its presents called together, images made 14 / 14.3 ms later
    * (paced 9.7 ms apart); FIFO at 4 ms: the second image is held to 23.7 ms, past the next frame's second Present at
    * 20.4 ms, which waits for it (U = 3). The game needs 18 ms from its last Present to the next frame: what it waits
    * in Present comes off its frame rate */
   static const struct scen fifo = { "fifo", true, true, 3, 3, 2, 4.0, 20.0, 18.0, { 0, 0.4 }, { 14.0, 14.3 }, 4.0,
                                     2.0, NULL, false };
   /* 2: MAILBOX, no ids, 3 images, none added: the next frame's second acquire finds none while the second image of
    * the frame before is held made */
   static const struct scen acq = { "acquire", false, false, 3, 3, 0, 4.0, 20.0, 2.0, { 0, 0.4 }, { 14.0, 14.3 }, 4.0,
                                    2.0, NULL, false };
   /* 3: frame latency 4, a frame every 50 ms (images made 10 / 10.3 ms after the calls, the second held to 34 ms): at
    * most 2 unfinished at a call, images to spare; 16 ms between the end of a hold and the next call */
   static const struct scen steady = { "steady", true, true, 4, 3, 2, 4.0, 50.0, 2.0, { 0, 0.4 }, { 10.0, 10.3 }, 7.0,
                                       3.0, NULL, false };
   static const struct scen ab = { "ab", true, true, 3, 3, 2, 4.0, 20.0, 2.0, { 0, 0.4 }, { 14.0, 14.3 }, 6.0, 2.0,
                                   "1", false };
   static const struct scen tear = { "teardown", true, true, 3, 3, 2, 4.0, 20.0, 2.0, { 0, 0.4 }, { 14.0, 14.3 }, 3.0,
                                     1.5, NULL, true };
   struct result r1, r0;
   if (!only || !strcmp(only, "fifo")) {
      r1 = run(&fifo, 1, dir, 1);
      show(&fifo, 1, &r1);
      r0 = run(&fifo, 0, dir, 2);
      show(&fifo, 0, &r0);
      const struct result rl = run(&fifo, 2, dir, 9);
      show(&fifo, 2, &rl);
      common(&fifo, &r1);
      common(&fifo, &r0);
      printf("test_pace_release: fifo: %.1f frames/s with the release, %.1f without, %.1f with no hold at all\n",
             r1.fps, r0.fps, rl.fps);
      /* the release gives the game the frame rate it has with no hold at all; without it the holds cost some */
      CHECK(SANITIZED || (r1.fps > 0.98 * rl.fps && r0.fps < 0.97 * r1.fps),
            "fifo: frame rate %.1f with the release, %.1f without, %.1f with no hold", r1.fps, r0.fps, rl.fps);
      CHECK(rl.driver == rl.presents && !rl.out_of_order && !rl.tc.rel_pw && !rl.tc.due_pw,
            "fifo, no hold: %u of %u at the driver, %u releases", rl.driver, rl.presents, rl.tc.rel_pw);
      CHECK(r1.tc.rel_pw > 20 && r0.tc.rel_pw == 0 && r0.tc.due_pw > 20 && !r0.tc.rel_acq,
            "fifo: releases at the frame latency %u (off: %u, due %u)", r1.tc.rel_pw, r0.tc.rel_pw, r0.tc.due_pw);
      CHECK(r1.tc.rel_extra <= 2 && r1.wait2 > 20, "fifo: %u releases not needed, %u vkWaitForPresent2KHR",
            r1.tc.rel_extra, r1.wait2);
      const double on = r1.tc.rel_pw ? r1.tc.blk / r1.tc.rel_pw : 0;
      const double off = r0.tc.due_pw ? r0.tc.blk / r0.tc.due_pw : 0;
      printf("test_pace_release: fifo: the Present's wait for the held image: %.2f ms each with the release, %.2f "
             "without\n", on, off);
      CHECK(SANITIZED || (on < 1.0 && off > 1.5 && r1.blocked_ms < 0.8 * r0.blocked_ms),
            "fifo: wait for the held image %.2f ms (off %.2f), the game in Present %.0f ms (off %.0f)", on, off,
            r1.blocked_ms, r0.blocked_ms);
      /* the default releases at an acquire only: at the frame latency it holds as with the release off */
      const struct result rd = run(&fifo, 3, dir, 10);
      show(&fifo, 3, &rd);
      common(&fifo, &rd);
      CHECK(!rd.tc.rel_pw && rd.tc.due_pw > 20 && (SANITIZED || rd.fps < 0.97 * r1.fps),
            "fifo, the default: releases at the frame latency %u, due %u, %.1f frames/s (with that release %.1f)",
            rd.tc.rel_pw, rd.tc.due_pw, rd.fps, r1.fps);
   }
   if (!only || !strcmp(only, "acquire")) {
      r1 = run(&acq, 1, dir, 3);
      show(&acq, 1, &r1);
      r0 = run(&acq, 0, dir, 4);
      show(&acq, 0, &r0);
      common(&acq, &r1);
      common(&acq, &r0);
      CHECK(r1.tc.rel_acq > 20 && !r1.tc.rel_pw && r0.tc.rel_acq == 0 && r0.tc.due_acq > 20,
            "acquire: releases %u (off: %u, due %u)", r1.tc.rel_acq, r0.tc.rel_acq, r0.tc.due_acq);
      const double on = r1.tc.rel_acq ? r1.tc.acq / r1.tc.rel_acq : 0;
      const double off = r0.tc.due_acq ? r0.tc.acq / r0.tc.due_acq : 0;
      printf("test_pace_release: acquire: the acquire's wait while a made image is held: %.2f ms each with the "
             "release, %.2f without\n", on, off);
      CHECK(SANITIZED || (on < 1.0 && off > 2.0), "acquire: wait while held %.2f ms (off %.2f)", on, off);
      /* the default releases there too, one image a release; XMX_LAYER_PACE_RELEASE_ALL=1 every made one */
      for (int how = 3; how <= 4; how++) {
         const struct result rd = run(&acq, how, dir, 8 + how);
         show(&acq, how, &rd);
         common(&acq, &rd);
         const double each = rd.tc.rel_acq ? rd.tc.acq / rd.tc.rel_acq : 0;
         CHECK(rd.tc.rel_acq > 20 && !rd.tc.due_acq && !rd.tc.rel_pw && (how == 4 || rd.tc.rel_img == rd.tc.rel_acq) &&
               (SANITIZED || each < 1.0),
               "acquire, %s: releases %u of %u images, due %u, the wait while held %.2f ms each", hows[how],
               rd.tc.rel_acq, rd.tc.rel_img, rd.tc.due_acq, each);
      }
   }
   if (!only || !strcmp(only, "steady")) {
      r1 = run(&steady, 1, dir, 5);
      show(&steady, 1, &r1);
      common(&steady, &r1);
      CHECK(!r1.tc.rel_acq && !r1.tc.rel_pw && !r1.tc.due_acq && !r1.tc.due_pw && !r1.tc.rel_img,
            "steady: %u releases, %u due, where the game does not wait for the layer", r1.tc.rel_acq + r1.tc.rel_pw,
            r1.tc.due_acq + r1.tc.due_pw);
   }
   if (!only || !strcmp(only, "ab")) {
      r1 = run(&ab, 1, dir, 6);
      show(&ab, 1, &r1);
      printf("test_pace_release: ab: %u stretch lines, releases %u in the allowed stretches and %u in the held-off "
             "ones, %u lines not in the parsers' form\n", r1.ab_lines, r1.ab_allowed_rel, r1.ab_off_rel, r1.ab_bad);
      CHECK(r1.driver == r1.presents && !r1.out_of_order, "ab: presents at the driver %u of %u, %u out of order",
            r1.driver, r1.presents, r1.out_of_order);
      /* a release can come in the moment a held-off stretch starts (the presenter still in a hold): one at most */
      CHECK(r1.ab_lines >= 3 && !r1.ab_bad && r1.ab_allowed_rel > 0 && r1.ab_off_rel <= r1.ab_off_lines,
            "ab: %u lines (%u bad), releases allowed %u, held off %u in %u stretches", r1.ab_lines, r1.ab_bad,
            r1.ab_allowed_rel, r1.ab_off_rel, r1.ab_off_lines);
   }
   if (!only || !strcmp(only, "teardown")) {
      for (int on = 1; on >= 0; on--) {
         r1 = run(&tear, on, dir, 7 + on);
         show(&tear, on, &r1);
         common(&tear, &r1);
         CHECK(r1.recreated == 1, "teardown: the swap chain made anew %u times", r1.recreated);
      }
   }
   printf("test_pace_release: %s\n", fails ? "FAILED" : "ok");
   return fails != 0;
}
