// ingest: decode Ogg Vorbis files through the three stb_vorbis entry points
// (memory, FILE*, push-data with fixed-size feeding) and print one summary
// line per entry point, including how much heap the decoder asked for.
//
//   ingest [-c CHUNK] [-m mem|file|push|all] FILE...
//
// Heap accounting covers every malloc/realloc/free made by stb_vorbis.c.
// Requests that would push live heap above INGEST_BUDGET bytes are refused
// (the decoder then sees NULL), so a single file cannot take the machine down.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifndef INGEST_BUDGET
#define INGEST_BUDGET (64u << 20)
#endif

static unsigned long long g_req, g_live, g_peak, g_refused, g_calls;

typedef struct { size_t n; size_t pad; } ihdr;

static void *ingest_malloc(size_t n)
{
   ihdr *h;
   g_req += n; g_calls++;
   if (g_live + n > INGEST_BUDGET) { g_refused++; return NULL; }
   h = (ihdr *) malloc(sizeof(ihdr) + n);
   if (!h) return NULL;
   h->n = n;
   g_live += n; if (g_live > g_peak) g_peak = g_live;
   return h + 1;
}

static void ingest_free(void *p)
{
   ihdr *h;
   if (!p) return;
   h = ((ihdr *) p) - 1;
   g_live -= h->n;
   free(h);
}

static void *ingest_realloc(void *p, size_t n)
{
   void *q;
   size_t old = 0;
   if (p) old = (((ihdr *) p) - 1)->n;
   q = ingest_malloc(n);
   if (!q) return NULL;
   if (p) { memcpy(q, p, old < n ? old : n); ingest_free(p); }
   return q;
}

#define malloc(n)    ingest_malloc(n)
#define free(p)      ingest_free(p)
#define realloc(p,n) ingest_realloc(p,n)
#ifndef STB_VORBIS_SRC
#define STB_VORBIS_SRC "../../stb_vorbis.c"
#endif
#include STB_VORBIS_SRC
#undef malloc
#undef free
#undef realloc

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
   const unsigned char *b = (const unsigned char *) p;
   while (n--) { h ^= *b++; h *= 1099511628211ull; }
   return h;
}

typedef struct {
   int err, derr, channels, rate;
   long long samples;
   uint64_t pcm, tags;
} result;

static void reset_counters(void) { g_req = g_live = g_peak = g_refused = g_calls = 0; }

static void hash_frame(result *r, int ch, float **out, int n)
{
   int i, c;
   for (i = 0; i < n; ++i)
      for (c = 0; c < ch; ++c)
         r->pcm = fnv(r->pcm, &out[c][i], sizeof(float));
   r->samples += n;
}

static void hash_tags(result *r, stb_vorbis *v)
{
   stb_vorbis_comment cm = stb_vorbis_get_comment(v);
   int i;
   if (cm.vendor) r->tags = fnv(r->tags, cm.vendor, strlen(cm.vendor) + 1);
   r->tags = fnv(r->tags, &cm.comment_list_length, sizeof(int));
   for (i = 0; i < cm.comment_list_length; ++i)
      r->tags = fnv(r->tags, cm.comment_list[i], strlen(cm.comment_list[i]) + 1);
}

static void run_pull(stb_vorbis *v, result *r)
{
   float **out; int ch, n;
   stb_vorbis_info info = stb_vorbis_get_info(v);
   r->channels = info.channels; r->rate = (int) info.sample_rate;
   hash_tags(r, v);
   while ((n = stb_vorbis_get_frame_float(v, &ch, &out)) > 0)
      hash_frame(r, ch, out, n);
   r->derr = stb_vorbis_get_error(v);
}

static void run_push(const unsigned char *data, int len, int chunk, result *r)
{
   int avail = chunk < len ? chunk : len, used = 0, err = 0, off;
   stb_vorbis *v = NULL;
   for (;;) {
      v = stb_vorbis_open_pushdata(data, avail, &used, &err, NULL);
      if (v || err != VORBIS_need_more_data || avail >= len) break;
      avail = avail + chunk < len ? avail + chunk : len;
   }
   if (!v) { r->err = err; return; }
   {
      stb_vorbis_info info = stb_vorbis_get_info(v);
      r->channels = info.channels; r->rate = (int) info.sample_rate;
   }
   hash_tags(r, v);
   off = used;
   avail = chunk;
   while (off < len) {
      float **out; int ch = 0, n = 0, got;
      int have = avail < len - off ? avail : len - off;
      got = stb_vorbis_decode_frame_pushdata(v, data + off, have, &ch, &out, &n);
      if (got == 0 && n == 0) {
         if (have >= len - off) break;      // nothing more to give
         avail += chunk;
         continue;
      }
      off += got;
      avail = chunk;
      if (n > 0) hash_frame(r, ch, out, n);
   }
   r->derr = stb_vorbis_get_error(v);
   stb_vorbis_close(v);
}

static unsigned char *slurp(const char *path, int *len)
{
   FILE *fp = fopen(path, "rb");
   unsigned char *buf; long n;
   if (!fp) return NULL;
   fseek(fp, 0, SEEK_END); n = ftell(fp); fseek(fp, 0, SEEK_SET);
   buf = (unsigned char *) malloc(n ? n : 1);
   if (n && fread(buf, 1, n, fp) != (size_t) n) { fclose(fp); free(buf); return NULL; }
   fclose(fp);
   *len = (int) n;
   return buf;
}

static void report(const char *path, const char *mode, int chunk, const result *r)
{
   const char *base = strrchr(path, '/');
   base = base ? base + 1 : path;
   printf("%s mode=%s chunk=%d err=%d derr=%d ch=%d rate=%d samples=%lld pcm=%016llx tags=%016llx req=%llu peak=%llu calls=%llu refused=%llu\n",
          base, mode, chunk, r->err, r->derr, r->channels, r->rate, r->samples,
          (unsigned long long) r->pcm, (unsigned long long) r->tags,
          g_req, g_peak, g_calls, g_refused);
   fflush(stdout);
}

int main(int argc, char **argv)
{
   int chunk = 4096, i;
   const char *mode = "all";
   for (i = 1; i < argc && argv[i][0] == '-'; i += 2) {
      if (i + 1 >= argc) break;
      if (!strcmp(argv[i], "-c")) chunk = atoi(argv[i + 1]);
      else if (!strcmp(argv[i], "-m")) mode = argv[i + 1];
   }
   if (chunk < 1) chunk = 1;
   for (; i < argc; ++i) {
      int len = 0;
      unsigned char *data = slurp(argv[i], &len);
      if (!data) { fprintf(stderr, "cannot read %s\n", argv[i]); return 2; }
      if (!strcmp(mode, "all") || !strcmp(mode, "mem")) {
         result r; int err = 0; stb_vorbis *v;
         memset(&r, 0, sizeof r); r.pcm = r.tags = 1469598103934665603ull;
         reset_counters();
         v = stb_vorbis_open_memory(data, len, &err, NULL);
         r.err = err;
         if (v) { run_pull(v, &r); stb_vorbis_close(v); }
         report(argv[i], "mem", 0, &r);
      }
      if (!strcmp(mode, "all") || !strcmp(mode, "file")) {
         result r; int err = 0; stb_vorbis *v;
         memset(&r, 0, sizeof r); r.pcm = r.tags = 1469598103934665603ull;
         reset_counters();
         v = stb_vorbis_open_filename(argv[i], &err, NULL);
         r.err = err;
         if (v) { run_pull(v, &r); stb_vorbis_close(v); }
         report(argv[i], "file", 0, &r);
      }
      if (!strcmp(mode, "all") || !strcmp(mode, "push")) {
         result r;
         memset(&r, 0, sizeof r); r.pcm = r.tags = 1469598103934665603ull;
         reset_counters();
         run_push(data, len, chunk, &r);
         report(argv[i], "push", chunk, &r);
      }
      free(data);
   }
   return 0;
}
