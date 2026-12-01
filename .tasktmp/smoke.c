#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "tommath.h"

static void print_mp(const char *label, const mp_int *a) {
   char buf[256];
   size_t written = 0;
   if (mp_to_radix(a, buf, sizeof(buf), &written, 16) == MP_OKAY) {
      printf("%s=%s ", label, buf);
   } else {
      printf("%s=<used=%d>", label, a->used);
   }
}

static int run_one(const char *ms, const char *bs, const char *es, const char *es2,
                   int N, int W) {
   mp_int m, b, e, e2, r1, r2;
   mp_fixed_expt_ctx *ctx = NULL;
   mp_fexpt_trace ta, tb;
   int rc = 0;
   mp_init_multi(&m, &b, &e, &e2, &r1, &r2, NULL);
   if (mp_read_radix(&m, ms, 16) != MP_OKAY || mp_read_radix(&b, bs, 16) != MP_OKAY ||
       mp_read_radix(&e, es, 16) != MP_OKAY || mp_read_radix(&e2, es2, 16) != MP_OKAY) {
      printf("read fail m=%s\n", ms); return 1;
   }
   if (mp_fixed_expt_init(&ctx, &m, N, W) != MP_OKAY) { printf("init fail N=%d W=%d m=%s\n", N, W, ms); return 1; }
   if (mp_fixed_exptmod(ctx, &b, &e, &r1) != MP_OKAY) { printf("fixed expt fail\n"); rc=1; goto out; }
   if (mp_exptmod(&b, &e, &m, &r2) != MP_OKAY) { printf("old expt fail\n"); rc=1; goto out; }
   if (mp_cmp(&r1, &r2) != MP_EQ) {
      printf("MISMATCH m=%s b=%s e=%s N=%d W=%d ", ms, bs, es, N, W);
      print_mp("fixed", &r1); print_mp("old", &r2); printf("\n");
      rc=1; goto out;
   }
   if (mp_fixed_expt_trace_init(&ta, ctx) != MP_OKAY ||
       mp_fixed_expt_trace_init(&tb, ctx) != MP_OKAY) { printf("trace init fail\n"); rc=1; goto trclear; }
   if (mp_fixed_exptmod_traced(ctx, &b, &e, &r1, &ta) != MP_OKAY) { printf("traced a fail ov=%d\n", ta.overflow); rc=1; }
   if (mp_fixed_exptmod_traced(ctx, &b, &e2, &r2, &tb) != MP_OKAY) { printf("traced b fail ov=%d e2=%s\n", tb.overflow, es2); rc=1; }
   if (!rc) {
      if (ta.overflow || tb.overflow) { printf("TRACE OVERFLOW %zu %zu cap %zu %zu\n", ta.len, tb.len, ta.cap, tb.cap); rc=1; }
      else if (ta.len != tb.len || memcmp(ta.ev, tb.ev, ta.len*sizeof(mp_fexpt_event)) != 0) {
         size_t k;
         printf("TRACE DIFFER len %zu vs %zu\n", ta.len, tb.len);
         for (k=0; k<ta.len && k<tb.len; k++) {
            if (memcmp(&ta.ev[k], &tb.ev[k], sizeof(mp_fexpt_event)) != 0) {
               printf(" first diff at %zu: A k=%d ph=%d i=%d j=%d kk=%d | B k=%d ph=%d i=%d j=%d kk=%d\n",
                  k, ta.ev[k].kind, ta.ev[k].phase, ta.ev[k].i, ta.ev[k].j, ta.ev[k].k,
                  tb.ev[k].kind, tb.ev[k].phase, tb.ev[k].i, tb.ev[k].j, tb.ev[k].k);
               break;
            }
         }
         rc=1;
      } else {
         printf("OK m=%s e=%s vs %s N=%d W=%d D=%d resused=%d events=%zu\n",
                ms, es, es2, N, W, MP_DIGIT_BIT, r1.used, ta.len);
      }
   }
trclear:
   mp_fixed_expt_trace_clear(&ta);
   mp_fixed_expt_trace_clear(&tb);
out:
   mp_fixed_expt_clear(ctx);
   mp_clear_multi(&m, &b, &e, &e2, &r1, &r2, NULL);
   return rc;
}

int main(void) {
   int fails = 0;
   {
      mp_int m,b,e,r; mp_fixed_expt_ctx *ctx=NULL;
      mp_init_multi(&m,&b,&e,&r,NULL);
      mp_set_u32(&m,97); mp_set_u32(&b,5); mp_set_u32(&e,13);
      if (mp_fixed_expt_init(&ctx,&m,2,8)!=MP_OKAY) { printf("init1 fail\n"); return 1; }
      if (mp_fixed_exptmod(ctx,&b,&e,&r)!=MP_OKAY || mp_cmp_d(&r,29)!=MP_EQ) {
         printf("hand 5^13 mod97 !=29\n"); fails++;
      } else printf("HAND 5^13 mod97 = 29 OK\n");
      mp_fixed_expt_clear(ctx); mp_clear_multi(&m,&b,&e,&r,NULL);
   }
   if (run_one("65","3","7","A",2,8)) fails++;          /* 3^7 mod101=66; e2=10 */
   if (run_one("101","2","8","F",2,16)) fails++;         /* 2^8 mod257=256; e2=15 */
   if (run_one("1","0","1","F",1,4)) fails++;            /* m=1 all zero */
   {
      /* spec edge: new entry returns 0 for m=1 even with exponent 0 */
      mp_int m,b,e,r; mp_fixed_expt_ctx *ctx=NULL;
      mp_init_multi(&m,&b,&e,&r,NULL);
      mp_set_u32(&m,1); mp_set_u32(&b,0); mp_set_u32(&e,0);
      if (mp_fixed_expt_init(&ctx,&m,1,4)!=MP_OKAY ||
          mp_fixed_exptmod(ctx,&b,&e,&r)!=MP_OKAY || mp_cmp_d(&r,0)!=MP_EQ) {
         printf("SPEC m=1 e=0 must be 0\n"); fails++;
      } else printf("SPEC m=1 e=0 -> 0 OK\n");
      mp_fixed_expt_clear(ctx); mp_clear_multi(&m,&b,&e,&r,NULL);
   }
   if (run_one("65","5","0","F",2,16)) fails++;         /* e=0 -> 1 */
   if (run_one("123456789ABCDEF123456789ABCDEF1","123456789ABCDEF","0123456789ABCDEF","FFFFFFFFFFFFFFFF",6,64)) fails++;
   if (run_one("123456789ABCDEF123456789ABCDEF1","DEADBEEFCAFEBABE","FFFFFFFFFFFFFFFF","0123456789ABCDEF",6,64)) fails++;
   if (run_one("A0000000000000000000000000000001","2","0123456789ABCDEF0123456789ABCDEF","FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF",6,128)) fails++;
   if (run_one("61","5","D","1",1,4)) fails++;          /* N=1 exact, W=4 */
   if (fails) { printf("SMOKE FAILURES=%d\n", fails); return 1; }
   printf("SMOKE ALL OK (MP_DIGIT_BIT=%d)\n", MP_DIGIT_BIT);
   return 0;
}
