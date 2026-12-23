/* test_pace.c - XMX_LAYER_PACE (src/pace.c) against a model of a driver and of an application that presents the way
 * vkd3d-proton does (acquire, then present, on one thread), in real time, about 17 s:
 *  1. presents at even intervals: every one stays on the caller's thread;
 *  2. frame generation's presents (three in a row and a fourth, with the times their images get ready on the GPU as
 *     measured in a game at 4x): they move to the layer's thread, keep their order, and go out apart;
 *     every present there carries a present fence, and by turns a present id, or a present id 2 with a present
 *     timing, and a present mode: each arrives as it was given;
 *     a present with a structure the layer does not know passes through, in its place in the order;
 *  3. even intervals again, until the presents are back on the caller's thread: 5 s after the rule went off, the order
 *     kept across the change (a busy machine wakes threads late, which can turn the rule on again: 20 s at most).
 * No release all along (the layer's last log line): every acquire finds an image, and present ids without present
 * waits say nothing about a frame latency.
 * It prints what it found and returns 1 on a failure. The spacing of part 2 is checked with a wide margin (a loaded
 * machine wakes threads late); the order, the threads and the structures are checked exactly. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../src/pace.h"

#define MS 1000000ull
#define MAXF 64
#define MAXLOG 8192

struct obj { void *disp; };   /* a dispatchable handle: its first word is what the layer finds its device by */
static void *disp_key = &disp_key;
static struct obj dev_o = { &disp_key }, queue_o = { &disp_key };
#define DEV ((VkDevice)(void *)&dev_o)
#define QUEUE ((VkQueue)(void *)&queue_o)
#define SWAP ((VkSwapchainKHR)(uintptr_t)0x5000)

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

/* ---- the driver ---- */
static pthread_mutex_t mm = PTHREAD_MUTEX_INITIALIZER;
static uint64_t fence_ready[MAXF];   /* by fence: when it signals; 0: not submitted */
static int n_fence, n_sem, n_images;
static uint64_t ready_at;            /* the application: when the image of its next present is ready */
static uint32_t next_image;
struct pres {
   uint64_t t, seq, id, id2, target;
   bool app_thread, has_id, has_id2, has_timing, has_mode, unknown;
   VkPresentModeKHR mode;
   uint32_t idx;
};
static struct pres plog[MAXLOG];
static int nlog;
static pthread_t app;

static VKAPI_ATTR VkResult VKAPI_CALL
m_QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f)
{
   (void)q, (void)n, (void)si;
   if (f) {
      pthread_mutex_lock(&mm);
      fence_ready[(uintptr_t)f] = ready_at > now_ns() ? ready_at : now_ns();
      pthread_mutex_unlock(&mm);
   }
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
   struct pres r = { .t = now_ns(), .app_thread = pthread_equal(pthread_self(), app), .idx = pi->pImageIndices[0] };
   for (const VkBaseInStructure *e = pi->pNext; e; e = e->pNext) {
      switch (e->sType) {
      case VK_STRUCTURE_TYPE_PRESENT_ID_KHR:
         r.has_id = true, r.id = ((const VkPresentIdKHR *)e)->pPresentIds[0];
         break;
      case VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR:
         r.has_id2 = true, r.id2 = ((const VkPresentId2KHR *)e)->pPresentIds[0];
         break;
      case VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT:
         r.has_timing = true, r.target = ((const VkPresentTimingsInfoEXT *)e)->pTimingInfos[0].targetTime;
         break;
      case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR:
         r.seq = (uintptr_t)((const VkSwapchainPresentFenceInfoKHR *)e)->pFences[0];
         break;
      case VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR:
         r.has_mode = true, r.mode = ((const VkSwapchainPresentModeInfoKHR *)e)->pPresentModes[0];
         break;
      default: r.unknown = true;
      }
   }
   pthread_mutex_lock(&mm);
   if (nlog < MAXLOG)
      plog[nlog++] = r;
   pthread_mutex_unlock(&mm);
   if (pi->pResults)
      pi->pResults[0] = VK_SUCCESS;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
m_AcquireNextImageKHR(VkDevice d, VkSwapchainKHR sw, uint64_t timeout, VkSemaphore s, VkFence f, uint32_t *idx)
{
   (void)d, (void)sw, (void)timeout, (void)s, (void)f;
   *idx = next_image++ % (uint32_t)n_images;
   return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_AcquireNextImage2KHR(VkDevice d, const VkAcquireNextImageInfoKHR *i, uint32_t *idx)
{
   return m_AcquireNextImageKHR(d, i->swapchain, i->timeout, i->semaphore, i->fence, idx);
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_CreateSwapchainKHR(VkDevice d, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *a,
                     VkSwapchainKHR *out)
{
   (void)d, (void)a;
   n_images = (int)ci->minImageCount;
   *out = SWAP;
   return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL
m_DestroySwapchainKHR(VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks *a)
{
   (void)d, (void)s, (void)a;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_GetSwapchainImagesKHR(VkDevice d, VkSwapchainKHR s, uint32_t *n, VkImage *im)
{
   (void)d, (void)s, (void)im;
   *n = (uint32_t)n_images;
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
   *out = (VkSemaphore)(uintptr_t)(0x100 + ++n_sem);
   return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL
m_DestroySemaphore(VkDevice d, VkSemaphore s, const VkAllocationCallbacks *a)
{
   (void)d, (void)s, (void)a;
   n_sem--;
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_CreateFence(VkDevice d, const VkFenceCreateInfo *ci, const VkAllocationCallbacks *a, VkFence *out)
{
   (void)d, (void)ci, (void)a;
   if (n_fence + 1 >= MAXF)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   *out = (VkFence)(uintptr_t)(++n_fence);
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
      pthread_mutex_lock(&mm);
      const uint64_t r = fence_ready[(uintptr_t)f[0]];
      pthread_mutex_unlock(&mm);
      const uint64_t t = now_ns();
      if (r && r <= t)
         return VK_SUCCESS;
      if (t >= end)
         return VK_TIMEOUT;
      sleep_until(r && r < end ? r : t + MS / 5 < end ? t + MS / 5 : end);
   }
}
static VKAPI_ATTR VkResult VKAPI_CALL
m_ResetFences(VkDevice d, uint32_t n, const VkFence *f)
{
   (void)d, (void)n;
   pthread_mutex_lock(&mm);
   fence_ready[(uintptr_t)f[0]] = 0;
   pthread_mutex_unlock(&mm);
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
   F(DestroySemaphore); F(CreateFence); F(DestroyFence); F(WaitForFences); F(ResetFences);
#undef F
   return NULL;
}

/* ---- the application ---- */
static struct xpace *P;
static PFN_vkAcquireNextImageKHR app_acquire;
static uint64_t seq;
static int fails;

#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAILED: " __VA_ARGS__); printf("\n"); } } while (0)

enum { PLAIN, ID1, ID2, ODD };

/* one present: acquire, then present with a present fence that carries the sequence number */
static void
present(uint64_t image_ready, int kind)
{
   uint32_t idx = 0;
   CHECK(app_acquire(DEV, SWAP, UINT64_MAX, VK_NULL_HANDLE, VK_NULL_HANDLE, &idx) == VK_SUCCESS, "acquire");
   const VkSemaphore wait = (VkSemaphore)(uintptr_t)0x900;
   const VkFence pf = (VkFence)(uintptr_t)++seq;
   const uint64_t id = 1000 + seq;
   const VkPresentModeKHR mode = VK_PRESENT_MODE_MAILBOX_KHR;
   const VkPresentTimingInfoEXT ti = { .sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT, .targetTime = 7000 + seq };
   VkSwapchainPresentFenceInfoKHR f = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR,
                                        .swapchainCount = 1, .pFences = &pf };
   VkPresentIdKHR i1 = { .sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR, .swapchainCount = 1, .pPresentIds = &id };
   VkPresentId2KHR i2 = { .sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR, .swapchainCount = 1, .pPresentIds = &id };
   VkPresentTimingsInfoEXT t = { .sType = VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT, .swapchainCount = 1,
                                 .pTimingInfos = &ti };
   VkSwapchainPresentModeInfoKHR m = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR,
                                       .swapchainCount = 1, .pPresentModes = &mode };
   VkPresentRegionsKHR odd = { .sType = VK_STRUCTURE_TYPE_PRESENT_REGIONS_KHR, .swapchainCount = 1 };
   const void *next = &f;
   if (kind == ID1)
      i1.pNext = next, next = &i1;
   if (kind == ID2) {
      i2.pNext = next, next = &i2;
      t.pNext = next, next = &t;
      m.pNext = next, next = &m;
   }
   if (kind == ODD)
      odd.pNext = next, next = &odd;
   VkResult res = VK_NOT_READY;
   const VkSwapchainKHR sw = SWAP;
   const VkPresentInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .pNext = next, .waitSemaphoreCount = 1,
                                 .pWaitSemaphores = &wait, .swapchainCount = 1, .pSwapchains = &sw,
                                 .pImageIndices = &idx, .pResults = &res };
   ready_at = image_ready;
   CHECK(xpace_present(P, QUEUE, &pi) == VK_SUCCESS && res == VK_SUCCESS, "present %llu", (unsigned long long)seq);
}

static int
cmp_d(const void *a, const void *b)
{
   const double x = *(const double *)a, y = *(const double *)b;
   return x < y ? -1 : x > y;
}

int
main(int argc, char **argv)
{
   char logf[512];
   snprintf(logf, sizeof(logf), "%s/test_pace.log", argc > 1 ? argv[1] : ".");
   remove(logf);
   setenv("XMX_LAYER_PACE", "1", 1);
   setenv("XMX_LAYER_PACE_RULE", "rate", 1);
   setenv("XMX_LAYER_PACE_LOG", logf, 1);
   unsetenv("XMX_LAYER_PACE_AB");
   app = pthread_self();
   P = xpace_create(DEV, m_gdpa);
   if (!P) {
      printf("test_pace: FAILED, no pacing object\n");
      return 1;
   }
   app_acquire = (PFN_vkAcquireNextImageKHR)xpace_proc(DEV, "vkAcquireNextImageKHR");
   PFN_vkCreateSwapchainKHR create = (PFN_vkCreateSwapchainKHR)xpace_proc(DEV, "vkCreateSwapchainKHR");
   PFN_vkDestroySwapchainKHR destroy = (PFN_vkDestroySwapchainKHR)xpace_proc(DEV, "vkDestroySwapchainKHR");
   CHECK(app_acquire && create && destroy, "the layer's swap chain commands");
   if (fails)
      return 1;
   const VkSwapchainCreateInfoKHR ci = { .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .minImageCount = 5,
                                         .imageExtent = { 1920, 1200 }, .presentMode = VK_PRESENT_MODE_MAILBOX_KHR };
   VkSwapchainKHR sw;
   CHECK(create(DEV, &ci, NULL, &sw) == VK_SUCCESS && sw == SWAP, "swap chain");

   /* 1: 300 presents 5 ms apart */
   uint64_t t = now_ns();
   for (int i = 0; i < 300; i++) {
      present(t, PLAIN);
      t += 5 * MS;
      sleep_until(t);
   }
   const int n1 = nlog;
   int on_app = 0;
   for (int i = 0; i < n1; i++)
      on_app += plog[i].app_thread;
   printf("test_pace: even presents: %d of %d on the caller's thread\n", on_app, n1);
   CHECK(n1 == 300 && on_app == 300, "part 1: every present on the caller's thread and at once");

   /* 2: 220 rendered frames of 28 ms, four presents each: three calls 0.4 ms apart, the fourth 14 ms later; their
    * images ready 20, 25.5, 25.8 and 32 ms after the frame's first call */
   const int frames = 220;
   for (int f = 0; f < frames; f++) {
      const int kind = f % 2 ? ID2 : ID1;
      present(t + 20 * MS, kind);
      sleep_until(t + 400000);
      present(t + 25500000, f == 150 ? ODD : kind);
      sleep_until(t + 800000);
      present(t + 25800000, kind);
      sleep_until(t + 14 * MS);
      present(t + 32 * MS, kind);
      t += 28 * MS;
      sleep_until(t);
   }
   /* 3: presents 5 ms apart, until the last 100 were made on the caller's thread */
   int n3 = 0;
   for (int back = 0; back < 100 && n3 < 4000; n3++) {
      present(t, PLAIN);
      t += 5 * MS;
      sleep_until(t);
      pthread_mutex_lock(&mm);
      back = nlog == (int)seq && plog[nlog - 1].app_thread ? back + 1 : 0;
      pthread_mutex_unlock(&mm);
   }
   CHECK(destroy != NULL, "destroy");
   destroy(DEV, SWAP, NULL);
   xpace_destroy(P);

   const int n = nlog, total = 300 + frames * 4 + n3;
   CHECK(n == total, "%d presents reached the driver, %d were made", n, total);
   /* the order, and what each present carried */
   int bad_order = 0, bad_struct = 0, first_deferred = -1, last_deferred = -1, odd_at = -1;
   for (int i = 0; i < n; i++) {
      const struct pres *r = &plog[i];
      bad_order += r->seq != (uint64_t)i + 1;
      if (!r->app_thread) {
         if (first_deferred < 0)
            first_deferred = i;
         last_deferred = i;
      }
      const int k = i - 300;   /* part 2's presents */
      if (k >= 0 && k < frames * 4) {
         const int f = k / 4;
         if (f == 150 && k % 4 == 1) {
            odd_at = i;
            bad_struct += !r->unknown || !r->app_thread;
         } else if (f % 2) {
            bad_struct += !(r->has_id2 && r->id2 == 1000 + r->seq && r->has_timing && r->target == 7000 + r->seq &&
                            r->has_mode && r->mode == VK_PRESENT_MODE_MAILBOX_KHR && !r->has_id && !r->unknown);
         } else {
            bad_struct += !(r->has_id && r->id == 1000 + r->seq && !r->has_id2 && !r->has_timing && !r->has_mode &&
                            !r->unknown);
         }
      } else {
         bad_struct += r->has_id || r->has_id2 || r->has_timing || r->has_mode || r->unknown;
      }
   }
   printf("test_pace: %d presents, %d out of order, %d with other structures than given; deferred from present %d to "
          "%d (frame generation's were %d to %d); the unknown structure passed through at %d\n", n, bad_order,
          bad_struct, first_deferred, last_deferred, 300, 300 + frames * 4 - 1, odd_at);
   CHECK(!bad_order, "the presents' order");
   CHECK(!bad_struct, "the presents' structures");
   /* deferred soon after frame generation began (48 calls and 8 checks), and until 5 s after the rule went off for the
    * last time (by the log's times): 700 to 1150 presents after frame generation ended, later only where the rule came
    * on again */
   double off = 0, through = 0;
   bool again = false;
   char hl[512];
   FILE *hf = fopen(logf, "r");
   while (hf && fgets(hl, sizeof(hl), hf)) {
      off = strstr(hl, " pacing off: ") ? atof(hl) : off;
      through = strstr(hl, " the presents pass through again") ? atof(hl) : through;
      again |= strstr(hl, "; on again ") != NULL;
   }
   if (hf)
      fclose(hf);
   printf("test_pace: the presents pass through again %.2f s after the rule went off%s\n", (through - off) / 1000,
          again ? " (it had come on again)" : "");
   CHECK(first_deferred >= 300 && first_deferred <= 300 + 80, "deferred from present %d", first_deferred);
   CHECK(n3 < 4000 && through > off + 4990 && through < off + 5500, "%d presents after frame generation, the rule off at "
         "%.0f ms, the presents passed through again at %.0f", n3, off, through);
   CHECK(last_deferred >= 300 + frames * 4 + 700 && (again || last_deferred <= 300 + frames * 4 + 1150),
         "deferred until present %d", last_deferred);
   /* the last 100 frames of part 2: on the layer's thread, and apart */
   double gaps[400];
   int ng = 0, on_layer = 0;
   const int from = 300 + (frames - 100) * 4, to = 300 + frames * 4;
   for (int i = from; i < to; i++) {
      on_layer += !plog[i].app_thread;
      if (i > from)
         gaps[ng++] = (double)(plog[i].t - plog[i - 1].t) / 1e6;
   }
   qsort(gaps, ng, sizeof(double), cmp_d);
   printf("test_pace: frame generation's last 400 presents: %d on the layer's thread; ms between presents p10 %.2f "
          "p50 %.2f p90 %.2f (the calls came 0.4, 0.4, 13.2 and 14 ms apart, the images were ready 5.5, 0.3, 6.2 and "
          "16 ms apart)\n", on_layer, gaps[ng / 10], gaps[ng / 2], gaps[ng * 9 / 10]);
   CHECK(on_layer >= 399, "frame generation's presents on the layer's thread");
   CHECK(gaps[ng / 10] > 4.0 && gaps[ng / 2] > 5.5 && gaps[ng / 2] < 8.5 && gaps[ng * 9 / 10] < 12.0,
         "frame generation's presents go out apart");
   CHECK(n_sem == 0, "%d semaphores left", n_sem);
   /* no release, none that would have been: "device gone; in all: release <acquire> acquire, <present wait> present
    * wait (...)" */
   FILE *lf = fopen(logf, "r");
   char line[1024];
   unsigned rel_acq = 99, rel_pw = 99;
   while (lf && fgets(line, sizeof(line), lf)) {
      const char *x = strstr(line, "device gone; in all: release ");
      if (x)
         sscanf(x, "device gone; in all: release %u acquire, %u present wait", &rel_acq, &rel_pw);
   }
   if (lf)
      fclose(lf);
   printf("test_pace: releases: %u by an acquire, %u by a present wait\n", rel_acq, rel_pw);
   CHECK(!rel_acq && !rel_pw, "releases where the game never waited: %u, %u", rel_acq, rel_pw);
   printf("test_pace: %s (the layer's log: %s)\n", fails ? "FAILED" : "ok", logf);
   return fails != 0;
}
