/* Polynomial-evaluation workload for LibTomMath.
 *
 * Each "poly" job evaluates a random integer polynomial of the given degree at
 * a random point of k digits with Horner's rule (acc = acc * x + c_i), the way
 * Kronecker-substitution packers and mixed-radix converters drive mp_mul.
 * "sqr" jobs run a chain of squarings, "mix" jobs multiply random signed pairs
 * of assorted shapes.
 *
 * usage: horner_bench [jobfile]      (default job list when no file is given)
 * job lines:  poly <k> <degree> <seed>
 *             sqr  <digits> <count> <seed>
 *             mix  <count> <maxdigits> <seed>
 * Output: one line per job with a digest of the results and the CPU time
 * spent computing them (digest time excluded).
 */
#include <tommath.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

static unsigned long long g_state;

static mp_err xs_source(void *out, size_t size)
{
   unsigned char *p = out;
   size_t i;
   for (i = 0; i < size; i++) {
      g_state ^= g_state << 13;
      g_state ^= g_state >> 7;
      g_state ^= g_state << 17;
      p[i] = (unsigned char)(g_state >> 24);
   }
   return MP_OKAY;
}

static void reseed(unsigned long long s)
{
   g_state = 0x9E3779B97F4A7C15ULL ^ (s * 0xD1B54A32D192ED03ULL);
   if (g_state == 0u) g_state = 1u;
}

static unsigned long long rnd(void)
{
   unsigned long long v;
   xs_source(&v, sizeof v);
   return v;
}

static double cpu_now(void)
{
   struct rusage ru;
   getrusage(RUSAGE_SELF, &ru);
   return (double)ru.ru_utime.tv_sec + (double)ru.ru_utime.tv_usec * 1e-6 +
          (double)ru.ru_stime.tv_sec + (double)ru.ru_stime.tv_usec * 1e-6;
}

#define CHECK(x) do { mp_err e_ = (x); if (e_ != MP_OKAY) { \
   fprintf(stderr, "error %s at %s:%d\n", mp_error_to_string(e_), __FILE__, __LINE__); exit(2); } } while (0)

/* digest from the sign, the bit length and residues modulo a few primes,
 * independent of the digit size */
static double g_digest_cpu;

static unsigned long long fold(unsigned long long h, const mp_int *a)
{
   static const mp_digit primes[] = { 268435399u, 268435367u, 268435361u };
   mp_digit r;
   size_t i;
   double t0 = cpu_now();
   h ^= (unsigned long long)mp_count_bits(a) * 2u + (mp_isneg(a) ? 1u : 0u);
   h *= 0x100000001b3ULL;
   for (i = 0; i < sizeof primes / sizeof primes[0]; i++) {
      CHECK(mp_div_d(a, primes[i], NULL, &r));
      h ^= (unsigned long long)r;
      h *= 0x100000001b3ULL;
   }
   h ^= (unsigned long long)mp_get_mag_u64(a);
   h *= 0x100000001b3ULL;
   g_digest_cpu += cpu_now() - t0;
   return h;
}

static unsigned long long job_poly(int k, int degree, unsigned long long seed)
{
   mp_int x, acc, c;
   unsigned long long h = 0xcbf29ce484222325ULL;
   int i;
   reseed(seed);
   CHECK(mp_init_multi(&x, &acc, &c, NULL));
   CHECK(mp_rand(&x, k));
   CHECK(mp_rand(&acc, k));
   for (i = 0; i < degree; i++) {
      CHECK(mp_rand(&c, 1 + (int)(rnd() % (unsigned long long)k)));
      if ((rnd() & 3u) == 0u) CHECK(mp_neg(&c, &c));
      CHECK(mp_mul(&acc, &x, &acc));
      CHECK(mp_add(&acc, &c, &acc));
   }
   h = fold(h, &acc);
   mp_clear_multi(&x, &acc, &c, NULL);
   return h;
}

static unsigned long long job_sqr(int digits, int count, unsigned long long seed)
{
   mp_int a, t;
   unsigned long long h = 0xcbf29ce484222325ULL;
   int i;
   reseed(seed);
   CHECK(mp_init_multi(&a, &t, NULL));
   for (i = 0; i < count; i++) {
      CHECK(mp_rand(&a, digits));
      CHECK(mp_mul(&a, &a, &t));
      h = fold(h, &t);
   }
   mp_clear_multi(&a, &t, NULL);
   return h;
}

static unsigned long long job_mix(int count, int maxdigits, unsigned long long seed)
{
   mp_int a, b, c;
   unsigned long long h = 0xcbf29ce484222325ULL;
   int i;
   reseed(seed);
   CHECK(mp_init_multi(&a, &b, &c, NULL));
   for (i = 0; i < count; i++) {
      int na = 1 + (int)(rnd() % (unsigned long long)maxdigits);
      int nb = 1 + (int)(rnd() % (unsigned long long)(1 + (rnd() & 1u ? maxdigits : maxdigits / 16)));
      CHECK(mp_rand(&a, na));
      CHECK(mp_rand(&b, nb));
      if (rnd() & 1u) CHECK(mp_neg(&a, &a));
      if (rnd() & 1u) CHECK(mp_neg(&b, &b));
      switch (rnd() % 3u) {
      case 0:
         CHECK(mp_mul(&a, &b, &c));
         h = fold(h, &c);
         break;
      case 1:
         CHECK(mp_mul(&a, &b, &a));
         h = fold(h, &a);
         break;
      default:
         CHECK(mp_mul(&a, &b, &b));
         h = fold(h, &b);
         break;
      }
   }
   mp_clear_multi(&a, &b, &c, NULL);
   return h;
}

static const char *default_jobs[] = {
   "poly 24 900 11",
   "poly 64 420 12",
   "poly 100 320 13",
   "poly 160 220 14",
   "sqr 1500 40 15",
   "mix 400 3000 16",
   NULL
};

static int run_line(const char *line)
{
   char kind[16];
   long p1, p2;
   unsigned long long seed, h;
   double t0, t1;
   if (sscanf(line, "%15s %ld %ld %llu", kind, &p1, &p2, &seed) != 4) return 0;
   g_digest_cpu = 0.0;
   t0 = cpu_now();
   if (strcmp(kind, "poly") == 0) {
      h = job_poly((int)p1, (int)p2, seed);
   } else if (strcmp(kind, "sqr") == 0) {
      h = job_sqr((int)p1, (int)p2, seed);
   } else if (strcmp(kind, "mix") == 0) {
      h = job_mix((int)p1, (int)p2, seed);
   } else {
      return 0;
   }
   t1 = cpu_now();
   printf("%-4s %6ld %6ld %4llu  digest %016llx  cpu_ms %9.1f\n", kind, p1, p2, seed, h,
          (t1 - t0 - g_digest_cpu) * 1e3);
   fflush(stdout);
   return 1;
}

int main(int argc, char **argv)
{
   double t0 = cpu_now();
   int i;
   mp_rand_source(xs_source);
   if (argc > 1) {
      char line[256];
      FILE *f = fopen(argv[1], "r");
      if (f == NULL) {
         perror(argv[1]);
         return 1;
      }
      while (fgets(line, sizeof line, f) != NULL) {
         if (line[0] != '#') run_line(line);
      }
      fclose(f);
   } else {
      for (i = 0; default_jobs[i] != NULL; i++) run_line(default_jobs[i]);
   }
   printf("total cpu_ms %.1f\n", (cpu_now() - t0) * 1e3);
   return 0;
}
