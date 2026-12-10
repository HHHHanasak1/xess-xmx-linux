/* test_submit.c - the driver-independent parts of XMX_LAYER_SUBMIT_BARRIER (src/submit.c): the switch, the Mesa and
 * kernel versions the mode is for, the kernel driver read from a sysfs tree, the order of the refusals, the barrier's
 * shape against every single-bit change of its masks, which command buffers of a call are left out (xsub_trim2,
 * xsub_trim) against the rule written a second time over every call of up to four submit infos with up to three
 * command buffers each, and the line of counters that tests/submittest.c reads.
 * test_submit <writable dir>          (test_submit env: prints what the environment says, for its own checks) */
#define _GNU_SOURCE
#include "../src/submit.h"

#include "../src/engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails;
static unsigned long long checks;
#define CHECK(c)                                                           \
   do {                                                                    \
      checks++;                                                            \
      if (!(c)) {                                                          \
         if (fails++ < 20)                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);   \
      }                                                                    \
   } while (0)

/* ---- the switch ---- */
/* what a child with these two variables (NULL: unset) says: "<drop|keep> <unset 0|1> <bad value|-> <any 0|1>" */
static void
check_env(const char *self, const char *sw, const char *any, const char *want)
{
   int fd[2];
   char got[200] = "";
   if (pipe(fd))
      return;
   const pid_t pid = fork();
   if (pid == 0) {
      if (sw)
         setenv("XMX_LAYER_SUBMIT_BARRIER", sw, 1);
      else
         unsetenv("XMX_LAYER_SUBMIT_BARRIER");
      if (any)
         setenv("XMX_LAYER_SUBMIT_BARRIER_ANY_DRIVER", any, 1);
      else
         unsetenv("XMX_LAYER_SUBMIT_BARRIER_ANY_DRIVER");
      dup2(fd[1], 1);
      execl(self, self, "env", (char *)NULL);
      _exit(127);
   }
   close(fd[1]);
   const ssize_t n = read(fd[0], got, sizeof(got) - 1);
   got[n > 0 ? n : 0] = 0;
   got[strcspn(got, "\n")] = 0;
   close(fd[0]);
   waitpid(pid, NULL, 0);
   checks++;
   if (strcmp(got, want) && fails++ < 20)
      fprintf(stderr, "FAIL XMX_LAYER_SUBMIT_BARRIER=%s ANY_DRIVER=%s: \"%s\", expected \"%s\"\n", sw ? sw : "(unset)",
              any ? any : "(unset)", got, want);
}

static void
test_switch(const char *self)
{
   const char *dflt = XSUB_DEFAULT == XSUB_DROP ? "drop" : "keep";
   char want[64];
   snprintf(want, sizeof(want), "%s 1 - 0", dflt);
   check_env(self, NULL, NULL, want);          /* unset: the default */
   check_env(self, "", NULL, want);            /* empty counts as unset */
   check_env(self, "drop", NULL, "drop 0 - 0");
   check_env(self, "keep", NULL, "keep 0 - 0");
   /* anything else must not leave anything out */
   check_env(self, "DROP", NULL, "keep 0 DROP 0");
   check_env(self, "1", NULL, "keep 0 1 0");
   check_env(self, "kep", NULL, "keep 0 kep 0");
   check_env(self, "drop ", NULL, "keep 0 drop  0");
   check_env(self, "nobarrier", NULL, "keep 0 nobarrier 0");
   check_env(self, "drop", "1", "drop 0 - 1");
   check_env(self, "drop", "0", "drop 0 - 0");
   check_env(self, "drop", "yes", "drop 0 - 0");
   check_env(self, "keep", "1", "keep 0 - 1");
}

/* ---- where the mode applies ---- */
static void
test_versions(void)
{
   static const struct {
      const char *info;
      bool known;
   } mesa[] = {
      { "Mesa 26.3.1", true },
      { "Mesa 26.3.1 (git-a38e2c0fb4)", true },   /* the package's build of the release tarball */
      { "Mesa 26.3.1 (git-b83dcdedbf)", true },
      { "Mesa 26.3.0", true },
      { "Mesa 26.3.0 (git-0a6fa60abb)", true },
      { "Mesa 26.3.2", true },
      { "Mesa 26.3.2 (git-c81dd8d180) xess-xmx-perf", true },   /* a perf build: its mark after the hash */
      { "Mesa 27.0.0-devel (git-3c83f865bf)", true },
      { "Mesa 27.0.0-devel", false },              /* a development version of another day */
      { "Mesa 27.0.0-devel (git-0123456789)", false },
      { "Mesa 27.0.0-devel (git-3c83f865bf) x", false },
      { "Mesa 27.0.0", false },
      { "Mesa 26.3.0-rc3", false },
      { "Mesa 26.3.10", false },
      { "Mesa 26.3.3", false },                    /* a release whose submission path was not read */
      { "Mesa 26.3.1-devel", false },
      { "Mesa 26.3.1(git-a38e2c0fb4)", false },
      { "Mesa 26.3", false },
      { "Mesa 26.1.2", false },
      { "Mesa 26.2.8", false },
      { "mesa 26.3.1", false },
      { " Mesa 26.3.1", false },
      { "Mesa 26.0.8-1ubuntu0.3 (LLVM 21.1.8)", false },
      { "", false },
      { NULL, false },
   };
   for (size_t i = 0; i < sizeof(mesa) / sizeof(mesa[0]); i++) {
      checks++;
      if (xsub_mesa_known(mesa[i].info) != mesa[i].known && fails++ < 20)
         fprintf(stderr, "FAIL xsub_mesa_known(\"%s\") is not %d\n", mesa[i].info ? mesa[i].info : "(null)",
                 mesa[i].known);
   }
   static const struct {
      const char *release;
      bool known;
   } kernel[] = {
      { "7.3.5-valve1-1-neptune-73-gb34e3e1d99a9", true },
      { "7.3.0", true },
      { "7.3", true },
      { "7.3.12-arch1-1", true },
      { "7.2.9", false },    /* no untyped data port flush at the end of a batch */
      { "7.4.0", false },    /* not read */
      { "7.30.1", false },
      { "17.3.0", false },
      { "6.18.58.1-microsoft-standard-WSL2", false },
      { "6.8.0", false },
      { "7", false },
      { "7.", false },
      { "x7.3", false },
      { "", false },
      { NULL, false },
   };
   for (size_t i = 0; i < sizeof(kernel) / sizeof(kernel[0]); i++) {
      checks++;
      if (xsub_kernel_known(kernel[i].release) != kernel[i].known && fails++ < 20)
         fprintf(stderr, "FAIL xsub_kernel_known(\"%s\") is not %d\n", kernel[i].release ? kernel[i].release : "(null)",
                 kernel[i].known);
   }
}

/* a sysfs tree of the test's own: dev/char/<major>:<minor>/device/driver -> <target> */
static void
test_kernel_driver(const char *dir)
{
   char root[400], path[600], cmd[700], out[64];
   snprintf(root, sizeof(root), "%s/sysfs", dir);
   snprintf(cmd, sizeof(cmd), "rm -rf '%s/sysfs'", dir);
   if (system(cmd))
      return;
   static const struct {
      unsigned major, minor;
      const char *target;   /* NULL: no driver link */
      const char *want;
   } nodes[] = {
      { 226, 128, "../../../bus/pci/drivers/xe", "xe" },
      { 226, 129, "../../../bus/pci/drivers/i915", "i915" },
      { 226, 130, "../../../../bus/platform/drivers/faux_driver", "faux_driver" },
      { 226, 131, "amdgpu", "amdgpu" },
      { 226, 132, NULL, "" },
      { 226, 0, "../../../bus/pci/drivers/xe", "xe" },
   };
   for (size_t i = 0; i < sizeof(nodes) / sizeof(nodes[0]); i++) {
      snprintf(cmd, sizeof(cmd), "mkdir -p '%s/dev/char/%u:%u/device'", root, nodes[i].major, nodes[i].minor);
      if (system(cmd))
         return;
      if (nodes[i].target) {
         snprintf(path, sizeof(path), "%s/dev/char/%u:%u/device/driver", root, nodes[i].major, nodes[i].minor);
         if (symlink(nodes[i].target, path))
            return;
      }
   }
   for (size_t i = 0; i < sizeof(nodes) / sizeof(nodes[0]); i++) {
      memset(out, 'x', sizeof(out));
      xsub_kernel_driver(root, nodes[i].major, nodes[i].minor, out, sizeof(out));
      CHECK(!strcmp(out, nodes[i].want));
   }
   /* a node that is not there, a buffer that is too small (cut off, terminated), no buffer at all */
   memset(out, 'x', sizeof(out));
   xsub_kernel_driver(root, 1, 2, out, sizeof(out));
   CHECK(out[0] == 0);
   memset(out, 'x', sizeof(out));
   xsub_kernel_driver(root, 226, 130, out, 5);
   CHECK(!strcmp(out, "faux") && out[5] == 'x');
   xsub_kernel_driver(root, 226, 128, out, 0);
   CHECK(out[5] == 'x');
}

static void
test_refusal(void)
{
   const struct xsub_where ok = { "vkd3d", true, "Mesa 26.3.1 (git-a38e2c0fb4)", true, "xe",
                                  "7.3.5-valve1-1-neptune-73-gb34e3e1d99a9", 0x3 };
   CHECK(xsub_refusal(&ok, false) == NULL);
   CHECK(xsub_refusal(&ok, true) == NULL);
   /* one condition at a time, and the first of two that fail */
   struct xsub_where w = ok;
   w.engine = "DXVK";
   CHECK(strstr(xsub_refusal(&w, false), "engine"));
   CHECK(strstr(xsub_refusal(&w, true), "engine"));     /* the override is not for other applications */
   w.engine = NULL;
   CHECK(strstr(xsub_refusal(&w, false), "engine"));
   w.engine = "vkd3d-proton";
   CHECK(strstr(xsub_refusal(&w, false), "engine"));
   /* the test is the one of src/engine.h, which XMX_LAYER_FSR and XMX_LAYER_FILL use for their defaults: the name
    * exactly */
   w.engine = "";
   CHECK(strstr(xsub_refusal(&w, false), "engine"));
   w.engine = "VKD3D";
   CHECK(strstr(xsub_refusal(&w, false), "engine"));
   w.engine = "vkd3d ";
   CHECK(strstr(xsub_refusal(&w, false), "engine"));
   CHECK(xmx_engine_is_vkd3d("vkd3d") && !xmx_engine_is_vkd3d("DXVK") && !xmx_engine_is_vkd3d("") &&
         !xmx_engine_is_vkd3d(NULL) && !xmx_engine_is_vkd3d("vkd3d-proton") && !strcmp(XMX_ENGINE_VKD3D, ok.engine));
   /* a default acts for vkd3d-proton, and not next to this project's patched driver */
   CHECK(xmx_default_acts("vkd3d", false) && !xmx_default_acts("vkd3d", true) && !xmx_default_acts("DXVK", false) &&
         !xmx_default_acts("DXVK", true) && !xmx_default_acts(NULL, false) && !xmx_default_acts("", false));
   CHECK(!strcmp(XMX_WHY_PATCHED("XMX_LAYER_FILL=cs"),
                 "the package's patched driver (not tested there); XMX_LAYER_FILL=cs turns it on"));
   w = ok;
   w.anv = false;
   CHECK(strstr(xsub_refusal(&w, false), "not Mesa's Intel driver"));
   CHECK(xsub_refusal(&w, true) == NULL);
   w.driver_info = "Mesa 26.1.2";
   CHECK(strstr(xsub_refusal(&w, false), "not Mesa's Intel driver"));
   w = ok;
   w.driver_info = "Mesa 26.1.2";
   CHECK(strstr(xsub_refusal(&w, false), "Mesa version"));
   CHECK(xsub_refusal(&w, true) == NULL);
   w = ok;
   w.xe2_xe3 = false;
   CHECK(strstr(xsub_refusal(&w, false), "Xe2 or Xe3"));
   w = ok;
   w.kernel_driver = "";
   CHECK(strstr(xsub_refusal(&w, false), "could not be read"));
   w.kernel_driver = NULL;
   CHECK(strstr(xsub_refusal(&w, false), "could not be read"));
   w.kernel_driver = "i915";
   CHECK(strstr(xsub_refusal(&w, false), "not the xe kernel driver"));
   w.kernel_driver = "xe2";
   CHECK(strstr(xsub_refusal(&w, false), "not the xe kernel driver"));
   CHECK(xsub_refusal(&w, true) == NULL);
   w = ok;
   w.kernel_release = "7.2.9";
   CHECK(strstr(xsub_refusal(&w, false), "kernel version"));
   w.kernel_release = "7.4.1";
   CHECK(strstr(xsub_refusal(&w, false), "kernel version"));
   CHECK(xsub_refusal(&w, true) == NULL);
   w = ok;
   w.families = 0;
   CHECK(strstr(xsub_refusal(&w, false), "queue family"));
   CHECK(strstr(xsub_refusal(&w, true), "queue family"));
}

/* ---- the barrier ---- */
static void
test_barrier(void)
{
   const VkMemoryBarrier2 full = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                   .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                   .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                                   .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                                   .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_HOST_READ_BIT };
   const VkDependencyInfo di = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1,
                                 .pMemoryBarriers = &full };
   CHECK(xsub_full_barrier2(&di));
   CHECK(!xsub_full_barrier2(NULL));
   /* every single bit of the four masks */
   for (int field = 0; field < 4; field++)
      for (int bit = 0; bit < 64; bit++) {
         VkMemoryBarrier2 m = full;
         VkFlags64 *f = field == 0 ? &m.srcStageMask : field == 1 ? &m.srcAccessMask : field == 2 ? &m.dstStageMask
                                                                                                 : &m.dstAccessMask;
         *f ^= 1ull << bit;
         VkDependencyInfo d = di;
         d.pMemoryBarriers = &m;
         CHECK(!xsub_full_barrier2(&d));
      }
   VkDependencyInfo d = di;
   VkMemoryBarrier2 two[2] = { full, full };
   d.memoryBarrierCount = 2;
   d.pMemoryBarriers = two;
   CHECK(!xsub_full_barrier2(&d));
   d = di;
   d.memoryBarrierCount = 0;
   CHECK(!xsub_full_barrier2(&d));
   d = di;
   d.pMemoryBarriers = NULL;
   CHECK(!xsub_full_barrier2(&d));
   d = di;
   d.bufferMemoryBarrierCount = 1;
   CHECK(!xsub_full_barrier2(&d));
   d = di;
   d.imageMemoryBarrierCount = 1;
   CHECK(!xsub_full_barrier2(&d));
   d = di;
   d.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
   CHECK(!xsub_full_barrier2(&d));
   d = di;
   d.pNext = &full;
   CHECK(!xsub_full_barrier2(&d));
   VkMemoryBarrier2 m = full;
   m.pNext = &di;
   d = di;
   d.pMemoryBarriers = &m;
   CHECK(!xsub_full_barrier2(&d));
   m = full;
   m.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
   CHECK(!xsub_full_barrier2(&d));

   /* through vkCmdPipelineBarrier */
   const VkMemoryBarrier full1 = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_HOST_READ_BIT };
   const VkPipelineStageFlags src = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              dst = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT;
   CHECK(xsub_full_barrier(src, dst, 0, 1, &full1, 0, 0));
   for (int bit = 0; bit < 32; bit++) {
      VkMemoryBarrier m1 = full1;
      CHECK(!xsub_full_barrier(src ^ (1u << bit), dst, 0, 1, &full1, 0, 0));
      CHECK(!xsub_full_barrier(src, dst ^ (1u << bit), 0, 1, &full1, 0, 0));
      CHECK(!xsub_full_barrier(src, dst, 1u << bit, 1, &full1, 0, 0));
      m1.srcAccessMask ^= 1u << bit;
      CHECK(!xsub_full_barrier(src, dst, 0, 1, &m1, 0, 0));
      m1 = full1;
      m1.dstAccessMask ^= 1u << bit;
      CHECK(!xsub_full_barrier(src, dst, 0, 1, &m1, 0, 0));
   }
   CHECK(!xsub_full_barrier(src, dst, 0, 0, &full1, 0, 0));
   CHECK(!xsub_full_barrier(src, dst, 0, 2, &full1, 0, 0));
   CHECK(!xsub_full_barrier(src, dst, 0, 1, NULL, 0, 0));
   CHECK(!xsub_full_barrier(src, dst, 0, 1, &full1, 1, 0));
   CHECK(!xsub_full_barrier(src, dst, 0, 1, &full1, 0, 1));
   VkMemoryBarrier m1 = full1;
   m1.pNext = &full1;
   CHECK(!xsub_full_barrier(src, dst, 0, 1, &m1, 0, 0));
   m1 = full1;
   m1.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
   CHECK(!xsub_full_barrier(src, dst, 0, 1, &m1, 0, 0));
   /* the masks of the two commands are the same numbers (Mesa widens the old ones) */
   CHECK((VkPipelineStageFlags2)src == full.srcStageMask && (VkPipelineStageFlags2)dst == full.dstStageMask &&
         (VkAccessFlags2)full1.srcAccessMask == full.srcAccessMask &&
         (VkAccessFlags2)full1.dstAccessMask == full.dstAccessMask);
}

/* ---- a call ----
 * Handles: the address of an entry of `pool`; those with an odd index are barrier command buffers. */
static char pool[64];
#define CB(i) ((VkCommandBuffer)(void *)&pool[i])
static bool
is_marked(void *user, VkCommandBuffer cb)
{
   (*(unsigned long long *)user)++;
   return (int)((char *)(void *)cb - pool) & 1;
}

/* The rule, a second time: the call's command buffers in one row; from the last one backwards, a barrier command
 * buffer goes, unless its submit info or its own entry forbids touching it (then it stays and nothing in front of
 * it goes), until the first one that is no barrier command buffer. */
struct item {
   uint32_t info;
   bool marked, forbidden;
};
static uint32_t
rule(const struct item *row, uint32_t n, uint32_t ninfos, uint32_t *count, uint32_t *kept)
{
   uint32_t dropped = 0;
   *kept = 0;
   for (uint32_t i = 0; i < ninfos; i++)
      count[i] = 0;
   for (uint32_t k = 0; k < n; k++)
      count[row[k].info]++;
   for (uint32_t k = n; k-- > 0;) {
      if (!row[k].marked)
         break;
      if (row[k].forbidden) {
         *kept = 1;
         break;
      }
      count[row[k].info]--;
      dropped++;
   }
   return dropped;
}

/* every call of n submit infos: each has 0 to 3 command buffers, any of which is a barrier command buffer or not, and
 * is plain, has a pNext chain, is protected, or (with command buffers) has a chain on its last command buffer's
 * entry. legacy: through xsub_trim, where the states are: plain, VkTimelineSemaphoreSubmitInfo chained (allowed),
 * that and another structure, another structure alone. */
static void
enumerate(uint32_t n, bool legacy)
{
   static const VkTimelineSemaphoreSubmitInfo tl = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
   static const VkDeviceGroupSubmitInfo dg = { .sType = VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO };
   static const VkTimelineSemaphoreSubmitInfo tl_dg = { .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                                        .pNext = &dg };
   static const VkFrameBoundaryEXT fb = { .sType = VK_STRUCTURE_TYPE_FRAME_BOUNDARY_EXT };
   /* per submit info: 15 choices of command buffers (count and which are barriers) x 4 states */
   uint32_t choice[4] = { 0, 0, 0, 0 };
   for (;;) {
      VkSubmitInfo2 si[4], out[4], before[4];
      VkSubmitInfo sl[4], outl[4], beforel[4];
      VkCommandBufferSubmitInfo cbi[4][3];
      VkCommandBuffer cbl[4][3];
      struct item row[12];
      uint32_t nrow = 0;
      memset(si, 0, sizeof(si));
      memset(sl, 0, sizeof(sl));
      memset(cbi, 0, sizeof(cbi));
      for (uint32_t i = 0; i < n; i++) {
         const uint32_t pattern = choice[i] % 15, state = choice[i] / 15;
         /* pattern 0: none; 1-2: one; 3-6: two; 7-14: three command buffers, the bits say which are barriers */
         const uint32_t count = pattern == 0 ? 0 : pattern < 3 ? 1 : pattern < 7 ? 2 : 3;
         const uint32_t bits = pattern - (count == 1 ? 1 : count == 2 ? 3 : count == 3 ? 7 : 0);
         si[i].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
         si[i].commandBufferInfoCount = count;
         si[i].pCommandBufferInfos = cbi[i];
         si[i].waitSemaphoreInfoCount = 7 + i;   /* (carried through untouched) */
         sl[i].sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
         sl[i].commandBufferCount = count;
         sl[i].pCommandBuffers = cbl[i];
         sl[i].signalSemaphoreCount = 9 + i;
         bool forbidden = false;
         if (legacy) {
            sl[i].pNext = state == 1 ? (const void *)&tl : state == 2 ? (const void *)&tl_dg
                                                        : state == 3 ? (const void *)&dg : NULL;
            forbidden = state >= 2;
         } else {
            if (state == 1)
               si[i].pNext = &fb;
            if (state == 2)
               si[i].flags = VK_SUBMIT_PROTECTED_BIT;
            forbidden = state == 1 || state == 2;
         }
         for (uint32_t k = 0; k < count; k++) {
            const bool marked = bits >> k & 1;
            /* (distinct handles all over the call: index 2 * slot + marked) */
            cbi[i][k].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
            cbi[i][k].commandBuffer = cbl[i][k] = CB(2 * (i * 3 + k) + (marked ? 1 : 0));
            row[nrow] = (struct item){ i, marked, forbidden };
            if (!legacy && state == 3 && k + 1 == count) {
               cbi[i][k].pNext = &fb;
               row[nrow].forbidden = true;
            }
            nrow++;
         }
      }
      uint32_t want_count[4], want_kept, kept = 0;
      const uint32_t want = rule(row, nrow, n, want_count, &want_kept);
      unsigned long long asked = 0;
      uint32_t got;
      if (legacy) {
         memset(outl, 0xee, sizeof(outl));
         memcpy(beforel, outl, sizeof(outl));
         got = xsub_trim(n, sl, outl, is_marked, &asked, &kept);
         if (got) {
            for (uint32_t i = 0; i < n; i++) {
               VkSubmitInfo x;
               memcpy(&x, &sl[i], sizeof(x));   /* (with its padding) */
               x.commandBufferCount = want_count[i];
               CHECK(!memcmp(&x, &outl[i], sizeof(x)));
            }
         } else {
            CHECK(!memcmp(beforel, outl, sizeof(outl)));
         }
      } else {
         memset(out, 0xee, sizeof(out));
         memcpy(before, out, sizeof(out));
         got = xsub_trim2(n, si, out, is_marked, &asked, &kept);
         if (got) {
            for (uint32_t i = 0; i < n; i++) {
               VkSubmitInfo2 x;
               memcpy(&x, &si[i], sizeof(x));
               x.commandBufferInfoCount = want_count[i];
               CHECK(!memcmp(&x, &out[i], sizeof(x)));
            }
         } else {
            CHECK(!memcmp(before, out, sizeof(out)));
         }
      }
      CHECK(got == want);
      CHECK(kept == want_kept);
      /* no more questions than the command buffers that go, plus the one that ends the run */
      CHECK(asked <= want + 1);
      uint32_t i = 0;
      while (i < n && ++choice[i] == 60)
         choice[i++] = 0;
      if (i == n)
         break;
   }
}

static void
test_trim(void)
{
   for (uint32_t n = 0; n <= 4; n++) {
      enumerate(n, false);
      enumerate(n, true);
   }
   /* more submit infos than the copy has room for: nothing goes, the last command buffer is counted if it is one */
   VkSubmitInfo2 si[XSUB_MAX_INFOS + 2], out[XSUB_MAX_INFOS + 2];
   VkSubmitInfo sl[XSUB_MAX_INFOS + 2], outl[XSUB_MAX_INFOS + 2];
   VkCommandBufferSubmitInfo cbi[2] = { { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = CB(0) },
                                        { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = CB(1) } };
   const VkCommandBuffer cbl[2] = { CB(0), CB(1) };
   memset(si, 0, sizeof(si));
   memset(sl, 0, sizeof(sl));
   for (uint32_t last = 1; last <= 2; last++) {
      /* (last 1: the call ends with the plain command buffer; 2: with the barrier command buffer) */
      for (uint32_t i = 0; i < XSUB_MAX_INFOS + 1; i++) {
         si[i] = (VkSubmitInfo2){ .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = last,
                                  .pCommandBufferInfos = cbi };
         sl[i] = (VkSubmitInfo){ .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = last,
                                 .pCommandBuffers = cbl };
      }
      /* an empty submit info at the very end does not hide the last command buffer */
      si[XSUB_MAX_INFOS + 1] = (VkSubmitInfo2){ .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
      sl[XSUB_MAX_INFOS + 1] = (VkSubmitInfo){ .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
      for (uint32_t n = XSUB_MAX_INFOS + 1; n <= XSUB_MAX_INFOS + 2; n++) {
         unsigned long long asked = 0;
         uint32_t kept = 0;
         CHECK(xsub_trim2(n, si, out, is_marked, &asked, &kept) == 0 && kept == last - 1 && asked == 1);
         kept = 0;
         CHECK(xsub_trim(n, sl, outl, is_marked, &asked, &kept) == 0 && kept == last - 1);
      }
      /* exactly as many as fit: the barrier command buffer of the last one goes */
      unsigned long long asked = 0;
      uint32_t kept = 0;
      CHECK(xsub_trim2(XSUB_MAX_INFOS, si, out, is_marked, &asked, &kept) == last - 1 && kept == 0);
      if (last == 2)
         CHECK(out[XSUB_MAX_INFOS - 1].commandBufferInfoCount == 1 && out[0].commandBufferInfoCount == 2 &&
               out[XSUB_MAX_INFOS - 1].pCommandBufferInfos == cbi);
   }
}

/* ---- counters ---- */
static void
test_stats(void)
{
   char line[900];
   const uint64_t s0 = xsub_stats_line(line, sizeof(line));
   CHECK(!strcmp(line, "submit: 0 queue submissions (0 submit infos): 0 barrier command buffers left out, 0 kept; "
                       "command buffers begun as the barrier's: 0 taken for it (0 recorded again or freed since), 0 "
                       "not (another command 0, another barrier 0, no barrier 0, the layer's time stamps 0, queue "
                       "family 0, unknown command 0, not ended 0, table full 0)"));
   atomic_store(&xsub_stats.calls, 2017);
   atomic_store(&xsub_stats.infos, 2617);
   atomic_store(&xsub_stats.dropped, 1503);
   atomic_store(&xsub_stats.kept, 20);
   atomic_store(&xsub_stats.marked, 188);
   atomic_store(&xsub_stats.forgotten, 187);
   for (int r = 0; r < XSUB_J_N; r++)
      atomic_store(&xsub_stats.rejected[r], (uint_fast64_t)(r + 1));
   const uint64_t s1 = xsub_stats_line(line, sizeof(line));
   CHECK(s1 != s0);
   CHECK(!strcmp(line, "submit: 2017 queue submissions (2617 submit infos): 1503 barrier command buffers left out, 20 "
                       "kept; command buffers begun as the barrier's: 188 taken for it (187 recorded again or freed "
                       "since), 36 not (another command 1, another barrier 2, no barrier 3, the layer's time stamps "
                       "4, queue family 5, unknown command 6, not ended 7, table full 8)"));
   /* every counter moves the number that says whether the line is news */
   uint64_t prev = s1;
   atomic_uint_fast64_t *all[] = { &xsub_stats.calls, &xsub_stats.dropped, &xsub_stats.kept, &xsub_stats.marked,
                                   &xsub_stats.forgotten, &xsub_stats.rejected[0], &xsub_stats.rejected[XSUB_J_N - 1] };
   for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
      atomic_fetch_add(all[i], 1);
      const uint64_t s = xsub_stats_line(line, sizeof(line));
      CHECK(s != prev);
      prev = s;
   }
   CHECK(!strcmp(xsub_reject_name(XSUB_J_N), "?"));
   /* a short buffer is cut off, not overrun */
   char small[16];
   memset(small, 'x', sizeof(small));
   xsub_stats_line(small, 8);
   CHECK(strlen(small) == 7 && small[8] == 'x');
}

int
main(int argc, char **argv)
{
   if (argc > 1 && !strcmp(argv[1], "env")) {
      printf("%s %d %s %d\n", xsub_mode() == XSUB_DROP ? "drop" : "keep", xsub_env_unset(),
             xsub_env_bad() ? xsub_env_bad() : "-", xsub_any_driver());
      return 0;
   }
   if (argc < 2) {
      fprintf(stderr, "usage: test_submit <writable dir>\n");
      return 2;
   }
   test_switch(argv[0]);
   test_versions();
   test_kernel_driver(argv[1]);
   test_refusal();
   test_barrier();
   test_trim();
   test_stats();
   printf("test_submit: %llu checks, %d failed\n", checks, fails);
   return fails != 0;
}
