/* test_pace_stall.c - XMX_LAYER_PACE (src/pace.c) when the GPU stalls while frame generation's presents are deferred,
 * on test_pace.c's model of a driver, in real time, about 7 s:
 *  1. an image made 2.6 s late (another program has the GPU, a reset), longer than one wait of the layer's watcher: the
 *     application presents on afterwards, that image included, in the same order, and the images go out apart again;
 *  2. the device lost while the layer waits for an image: the presents after that reach the driver on the
 *     application's thread.
 * In both the present call must not wait for good for the image's fence. It prints what it found and returns 1 on a
 * failure; after 30 s it takes itself for hung. */
#define main test_pace_main
#include "test_pace.c"
#undef main
#include <signal.h>
#include <unistd.h>

static bool lost;   /* the device is lost: waits for a fence fail */

static VKAPI_ATTR VkResult VKAPI_CALL
s_WaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t timeout)
{
   return __atomic_load_n(&lost, __ATOMIC_ACQUIRE) ? VK_ERROR_DEVICE_LOST : m_WaitForFences(d, n, f, all, timeout);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
s_gdpa(VkDevice d, const char *name)
{
   return strcmp(name, "vkWaitForFences") ? m_gdpa(d, name) : (PFN_vkVoidFunction)s_WaitForFences;
}

static void
hung(int sig)
{
   (void)sig;
   static const char msg[] = "test_pace_stall: FAILED, a present call does not return\n";
   if (write(STDOUT_FILENO, msg, sizeof(msg) - 1) < 0)
      _exit(2);
   _exit(1);
}

/* frame generation's presents as in test_pace.c's part 2: n rendered frames from t on; the time after the last */
static uint64_t
frames(uint64_t t, int n)
{
   for (int f = 0; f < n; f++) {
      present(t + 20 * MS, PLAIN);
      sleep_until(t + 400000);
      present(t + 25500000, PLAIN);
      sleep_until(t + 800000);
      present(t + 25800000, PLAIN);
      sleep_until(t + 14 * MS);
      present(t + 32 * MS, PLAIN);
      t += 28 * MS;
      sleep_until(t);
   }
   return t;
}

/* of the presents from `from` to `to` that reached the driver: how many on the layer's thread, and the middle one of
 * the times between them, ms */
static int
on_layer(int from, int to, double *mid)
{
   static double g[MAXLOG];
   int n = 0, k = 0;
   for (int i = from; i < to; i++) {
      n += !plog[i].app_thread;
      if (i > from)
         g[k++] = (double)(plog[i].t - plog[i - 1].t) / 1e6;
   }
   qsort(g, k, sizeof(double), cmp_d);
   *mid = k ? g[k / 2] : 0;
   return n;
}

int
main(int argc, char **argv)
{
   char logf[512];
   snprintf(logf, sizeof(logf), "%s/test_pace_stall.log", argc > 1 ? argv[1] : ".");
   remove(logf);
   setenv("XMX_LAYER_PACE", "1", 1);
   setenv("XMX_LAYER_PACE_LOG", logf, 1);
   unsetenv("XMX_LAYER_PACE_AB");
   signal(SIGALRM, hung);
   alarm(30);
   app = pthread_self();
   P = xpace_create(DEV, s_gdpa);
   if (!P) {
      printf("test_pace_stall: FAILED, no pacing object\n");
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

   /* 1: the stall. The image of one present is made 2.6 s later, those of the next three right after it; then the
    * application finds no free image until the GPU is through */
   uint64_t t = frames(now_ns(), 60);
   const uint64_t end = t + 2600 * MS;
   for (int i = 0; i < 4; i++) {
      present(end + (uint64_t)i * MS, PLAIN);
      sleep_until(t + (uint64_t)(i + 1) * MS);
   }
   sleep_until(end + 10 * MS);
   t = frames(end + 10 * MS, 60);
   sleep_until(t + 100 * MS);
   pthread_mutex_lock(&mm);
   const int n1 = nlog;
   pthread_mutex_unlock(&mm);
   CHECK(n1 == 60 * 4 + 4 + 60 * 4, "%d presents reached the driver, %d were made", n1, 60 * 4 + 4 + 60 * 4);
   double mid;
   const int late = on_layer(n1 - 100, n1, &mid);
   printf("test_pace_stall: an image 2.6 s late: the application presents on; of the last 100 presents %d on the "
          "layer's thread, %.2f ms apart (p50)\n", late, mid);
   CHECK(late == 100 && mid > 5.5 && mid < 8.5, "pacing after the stall: %d of 100 on the layer's thread, %.2f ms",
         late, mid);

   /* 2: the device lost, with images in flight */
   t = frames(now_ns(), 3);
   __atomic_store_n(&lost, true, __ATOMIC_RELEASE);
   frames(t, 10);
   destroy(DEV, SWAP, NULL);
   xpace_destroy(P);
   const int n2 = nlog, all = n1 + 13 * 4;
   CHECK(n2 == all, "%d presents reached the driver, %d were made", n2, all);
   const int last = on_layer(n2 - 20, n2, &mid);
   printf("test_pace_stall: the device lost: of the last 20 presents %d on the layer's thread\n", last);
   CHECK(!last, "presents still deferred after the device was lost: %d of 20", last);
   int bad = 0;
   for (int i = 0; i < n2; i++)
      bad += plog[i].seq != (uint64_t)i + 1;
   CHECK(!bad, "%d presents out of order", bad);
   CHECK(n_sem == 0, "%d semaphores left", n_sem);
   int said_late = 0, said_lost = 0;
   char line[1024];
   FILE *f = fopen(logf, "r");
   while (f && fgets(line, sizeof(line), f)) {
      said_late += strstr(line, "not made after 2 s") != NULL;
      said_lost += strstr(line, "fence wait failed") != NULL;
   }
   if (f)
      fclose(f);
   CHECK(said_late == 1 && said_lost >= 1, "log: %d lines about the late image, %d about the lost device", said_late,
         said_lost);
   printf("test_pace_stall: %s (the layer's log: %s)\n", fails ? "FAILED" : "ok", logf);
   return fails != 0;
}
