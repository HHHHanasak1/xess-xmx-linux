/* drawprof.c - see drawprof.h; built into the layer only with XMX_LAYER_TOOLS=1 (layer/build.sh) */
#define _GNU_SOURCE
#include "drawprof.h"
#if !XMX_LAYER_TOOLS
#error "drawprof.c belongs to the layer with the developer tools: build it with -DXMX_LAYER_TOOLS=1"
#endif

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>
#include <unistd.h>

static once_flag once = ONCE_FLAG_INIT;
static char out_path[512], ctl_path[520], spv_dir[512];
static char trace_prefix[17];    /* XMX_LAYER_DRAWPROF_TRACE, lower case */
static bool enabled;
static atomic_bool active;
static struct xdp_pipe *_Atomic all;
static atomic_uint_fast64_t lost, presents, untimed[XDP_U_N];
static mtx_t mtx;                /* the report and the control state */
static double t_poll, t_on, t_dump; /* t_dump > 0: a report is due at that time */
static uint64_t presents_on, presents_off;
static atomic_uint recording;    /* 1, 2, ...: the reports go to <path>.r<n> */
/* XMX_LAYER_DRAWPROF_CMDS: the pseudo pipelines, made once at the start (a report lists only those with calls) */
#define CMDBUF_FAMILIES 16       /* queue families 0..15; one more entry for the others */
static bool cmds;
static struct xdp_pipe *cmd_pipes[XDP_C_N], *cmdbuf_pipes[CMDBUF_FAMILIES + 1];
static atomic_uint_fast64_t cmdbufs_open;   /* harvested without their end time stamp */
/* XMX_LAYER_DRAWPROF_CMDS_TRACE: the lines of each type in this recording */
static bool cmds_trace;
static atomic_uint trace_lines[XDP_C_N];
static const char *const cmd_names[XDP_C_N] = {
#define X(e, v, s) [v] = s,
   XDP_CMD_TYPES(X)
#undef X
};

static double
now(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void
init(void)
{
   mtx_init(&mtx, mtx_plain);
   const char *e = getenv("XMX_LAYER_DRAWPROF");
   if (!e || !*e || !strcmp(e, "0"))
      return;
   snprintf(out_path, sizeof(out_path), "%s", e);
   snprintf(ctl_path, sizeof(ctl_path), "%s.on", e);
   const char *s = getenv("XMX_LAYER_DRAWPROF_SPV");
   if (s && *s)
      snprintf(spv_dir, sizeof(spv_dir), "%s", s);
   const char *tr = getenv("XMX_LAYER_DRAWPROF_TRACE");
   for (size_t i = 0; tr && tr[i] && i + 1 < sizeof(trace_prefix); i++)
      trace_prefix[i] = (char)tolower((unsigned char)tr[i]);
   enabled = true;
   const char *c = getenv("XMX_LAYER_DRAWPROF_CMDS");
   if (c && *c && strcmp(c, "0")) {
      cmds = true;
      for (unsigned t = 1; t < XDP_C_N; t++)
         cmd_pipes[t] = xdp_pipe_new(NULL, 0, 0, XDP_CMD_OTH | t, 0);
      for (unsigned f = 0; f <= CMDBUF_FAMILIES; f++) {
         const uint64_t qf = f < CMDBUF_FAMILIES ? f : 0xff;
         cmdbuf_pipes[f] = xdp_pipe_new(NULL, 0, 0, XDP_CMD_OTH | qf << 8 | XDP_C_CMDBUF, 0);
      }
      const char *t = getenv("XMX_LAYER_DRAWPROF_CMDS_TRACE");
      cmds_trace = t && *t && strcmp(t, "0");
   }
}

bool
xdp_enabled(void)
{
   call_once(&once, init);
   return enabled;
}

bool
xdp_cmds(void)
{
   call_once(&once, init);
   return cmds;
}

bool
xdp_cmds_trace(void)
{
   call_once(&once, init);
   return cmds_trace;
}

bool
xdp_trace_take(unsigned type)
{
   if (!cmds_trace || !xdp_active() || type >= XDP_C_N ||
       atomic_load_explicit(&trace_lines[type], memory_order_relaxed) >= XDP_TRACE_MAX)
      return false;
   return atomic_fetch_add_explicit(&trace_lines[type], 1, memory_order_relaxed) < XDP_TRACE_MAX;
}

const char *
xdp_cmd_name(unsigned type)
{
   return type < XDP_C_N && cmd_names[type] ? cmd_names[type] : "?";
}

void
xdp_cmdbuf_open(void)
{
   atomic_fetch_add_explicit(&cmdbufs_open, 1, memory_order_relaxed);
}

struct xdp_pipe *
xdp_cmd_pipe(unsigned type)
{
   return type < XDP_C_N ? cmd_pipes[type] : NULL;
}

struct xdp_pipe *
xdp_cmdbuf_pipe(unsigned family)
{
   return cmdbuf_pipes[family < CMDBUF_FAMILIES ? family : CMDBUF_FAMILIES];
}

void
xdp_cmd_table(xdp_log_fn log)
{
   static atomic_flag logged = ATOMIC_FLAG_INIT;
   if (!cmds || atomic_flag_test_and_set(&logged))
      return;
   log("drawprof: XMX_LAYER_DRAWPROF_CMDS: commands are pseudo pipelines vs=fs=cs=0, oth=%016llx|type:",
       (unsigned long long)XDP_CMD_OTH);
   char line[256];
   size_t n = 0;
   for (unsigned t = 1; t < XDP_C_N; t++) {
      const int k = snprintf(line + n, sizeof(line) - n, " %02x=%s", t, cmd_names[t]);
      n = k < 0 ? n : n + (size_t)k < sizeof(line) ? n + (size_t)k : sizeof(line) - 1;
      if (n > 100 || t + 1 == XDP_C_N) {
         log("drawprof: %s", line);
         n = 0;
      }
   }
   log("drawprof:  ff=whole primary command buffer (oth bits 8-15: queue family, ff from 16 on; c0de0000000000ff = "
       "family 0)");
}

unsigned
xdp_recording(void)
{
   return atomic_load(&recording);
}

bool
xdp_active(void)
{
   return atomic_load_explicit(&active, memory_order_relaxed);
}

uint64_t
xdp_hash(const uint32_t *code, size_t bytes)
{
   uint64_t h = 14695981039346656037ull;   /* FNV-1a over the bytes */
   const uint8_t *b = (const uint8_t *)code;
   for (size_t i = 0; i < bytes; i++)
      h = (h ^ b[i]) * 1099511628211ull;
   if (!h)
      h = 1;
   if (spv_dir[0] && code && bytes) {
      char p[600];
      snprintf(p, sizeof(p), "%s/%016llx.spv", spv_dir, (unsigned long long)h);
      if (access(p, F_OK)) {
         char tmp[620];
         snprintf(tmp, sizeof(tmp), "%s.%d.tmp", p, (int)getpid());
         FILE *f = fopen(tmp, "wb");
         if (f) {
            const bool ok = fwrite(code, 1, bytes, f) == bytes;
            if (fclose(f) == 0 && ok)
               rename(tmp, p);
            else
               unlink(tmp);
         }
      }
   }
   return h;
}

bool
xdp_traced(uint64_t h)
{
   call_once(&once, init);
   if (!h || !trace_prefix[0])
      return false;
   char s[17];
   snprintf(s, sizeof(s), "%016llx", (unsigned long long)h);
   return !strncmp(s, trace_prefix, strlen(trace_prefix));
}

struct xdp_pipe *
xdp_pipe_new(void *dev, uint64_t vs, uint64_t fs, uint64_t oth, uint64_t cs)
{
   struct xdp_pipe *p = calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   p->dev = dev;
   p->vs = vs;
   p->fs = fs;
   p->oth = oth;
   p->cs = cs;
   struct xdp_pipe *head = atomic_load(&all);
   do
      p->next = head;
   while (!atomic_compare_exchange_weak(&all, &head, p));
   return p;
}

void
xdp_add(struct xdp_pipe *p, uint64_t ns)
{
   atomic_fetch_add_explicit(&p->n, 1, memory_order_relaxed);
   atomic_fetch_add_explicit(&p->ns, ns, memory_order_relaxed);
}

void
xdp_untimed(unsigned r)
{
   if (r < XDP_U_N && xdp_active())
      atomic_fetch_add_explicit(&untimed[r], 1, memory_order_relaxed);
}

void
xdp_lost(unsigned n)
{
   atomic_fetch_add_explicit(&lost, n, memory_order_relaxed);
}

static void
report(xdp_log_fn log, double secs, uint64_t npresents)
{
   char tmp[600];
   char path[540];
   snprintf(path, sizeof(path), "%s.r%u", out_path, atomic_load(&recording));
   snprintf(tmp, sizeof(tmp), "%s.%d.tmp", path, (int)getpid());
   FILE *f = fopen(tmp, "w");
   if (!f) {
      log("drawprof: cannot write %s", tmp);
      return;
   }
   uint64_t total = 0, calls = 0, cb_total = 0;
   fprintf(f, "# seconds %.2f presents %llu lost %llu\n", secs, (unsigned long long)npresents,
           (unsigned long long)atomic_load(&lost));
   fprintf(f, "# untimed: no pipeline %llu, command buffer begun before the recording %llu, secondary %llu",
           (unsigned long long)atomic_exchange(&untimed[XDP_U_NOPIPE], 0),
           (unsigned long long)atomic_exchange(&untimed[XDP_U_NOTBEGUN], 0),
           (unsigned long long)atomic_exchange(&untimed[XDP_U_SECONDARY], 0));
   if (cmds)
      fprintf(f, "; draws/dispatches/commands where no time stamp may go %llu; commands: command buffer begun "
                 "before the recording %llu, secondary %llu, queue family without graphics and compute %llu; "
                 "command buffers without their end (in lost) %llu",
              (unsigned long long)atomic_exchange(&untimed[XDP_U_NOSTAMP], 0),
              (unsigned long long)atomic_exchange(&untimed[XDP_U_CMD_NOTBEGUN], 0),
              (unsigned long long)atomic_exchange(&untimed[XDP_U_CMD_SECONDARY], 0),
              (unsigned long long)atomic_exchange(&untimed[XDP_U_CMD_FAMILY], 0),
              (unsigned long long)atomic_load(&cmdbufs_open));
   fputc('\n', f);
   fprintf(f, "# generated commands: %llu calls, each timed as one call of the pipeline bound (%llu without one, "
              "under no pipeline)\n",
           (unsigned long long)atomic_exchange(&untimed[XDP_U_DGC], 0),
           (unsigned long long)atomic_exchange(&untimed[XDP_U_DGC_NOPIPE], 0));
   fprintf(f, "vs,fs,oth,cs,calls,gpu_us\n");
   for (struct xdp_pipe *p = atomic_load(&all); p; p = p->next) {
      const uint64_t n = atomic_exchange(&p->n, 0), ns = atomic_exchange(&p->ns, 0);
      if (!n)
         continue;
      fprintf(f, "%016llx,%016llx,%016llx,%016llx,%llu,%.1f\n", (unsigned long long)p->vs,
              (unsigned long long)p->fs, (unsigned long long)p->oth, (unsigned long long)p->cs,
              (unsigned long long)n, ns / 1000.0);
      /* XMX_LAYER_DRAWPROF_CMDS: a whole command buffer is no call */
      if (!p->vs && !p->fs && !p->cs && (p->oth & ~0xff00ull) == (XDP_CMD_OTH | XDP_C_CMDBUF)) {
         cb_total += ns;
         continue;
      }
      total += ns;
      calls += n;
   }
   const bool ok = fclose(f) == 0;
   if (ok)
      rename(tmp, path);
   else
      unlink(tmp);
   char cbs[64] = "";
   if (cmds)
      snprintf(cbs, sizeof(cbs), " (command buffers %.1f ms)", cb_total / 1e6);
   log("drawprof: %.1f s, %llu presents, %llu calls, %.1f ms GPU%s -> %s", secs, (unsigned long long)npresents,
       (unsigned long long)calls, total / 1e6, cbs, path);
}

void
xdp_present(xdp_log_fn log)
{
   atomic_fetch_add_explicit(&presents, 1, memory_order_relaxed);
   const double t = now();
   if (t - t_poll < 0.25 || mtx_trylock(&mtx) != thrd_success)
      return;
   t_poll = t;
   const bool on = !access(ctl_path, F_OK);
   if (on && !xdp_active() && !t_dump) {
      /* a new recording: forget what earlier calls left */
      for (struct xdp_pipe *p = atomic_load(&all); p; p = p->next) {
         atomic_store(&p->n, 0);
         atomic_store(&p->ns, 0);
      }
      atomic_store(&lost, 0);
      atomic_store(&cmdbufs_open, 0);
      for (unsigned k = 0; k < XDP_C_N; k++)
         atomic_store(&trace_lines[k], 0);
      t_on = t;
      atomic_fetch_add(&recording, 1);
      presents_on = atomic_load(&presents);
      atomic_store(&active, true);
      log("drawprof: recording");
   } else if (!on && xdp_active()) {
      atomic_store(&active, false);
      presents_off = atomic_load(&presents);
      t_dump = t + 2.0;   /* the command buffers recorded until now are harvested when they are reused */
   } else if (t_dump && t >= t_dump) {
      report(log, t_dump - 2.0 - t_on, presents_off - presents_on);
      t_dump = 0;
   }
   mtx_unlock(&mtx);
}
