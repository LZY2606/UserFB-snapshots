// Replays a small batch of data-quality rules the way our ingest service runs
// them: every rule is compiled once and then evaluated for each incoming batch.
// Prints CPU time per evaluation and heap allocations per evaluation for a
// clean batch and for a batch with gaps / out-of-range readings.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <string>
#include <vector>
#include <sys/resource.h>

#include "../exprtk.hpp"

static unsigned long g_allocs = 0;

void* operator new(std::size_t n)
{
   ++g_allocs;
   void* p = std::malloc(n ? n : 1);
   if (!p) throw std::bad_alloc();
   return p;
}

void* operator new[](std::size_t n)
{
   ++g_allocs;
   void* p = std::malloc(n ? n : 1);
   if (!p) throw std::bad_alloc();
   return p;
}

void operator delete  (void* p) throw()              { std::free(p); }
void operator delete[](void* p) throw()              { std::free(p); }
void operator delete  (void* p, std::size_t) throw() { std::free(p); }
void operator delete[](void* p, std::size_t) throw() { std::free(p); }

static double cpu_seconds()
{
   rusage ru;
   getrusage(RUSAGE_SELF, &ru);
   return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 +
          ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

typedef double T;

struct rule_t
{
   const char* name;
   const char* text;
};

static const rule_t rules[] =
{
   { "mean_valid",
     " var n := 0; var s := 0;                                    "
     " for (var i := 0; i < readings[]; i += 1)                   "
     " {                                                          "
     "    if (readings[i] != readings[i]) continue;               "
     "    if (readings[i] < lo or readings[i] > hi) continue;     "
     "    s += readings[i];                                       "
     "    n += 1;                                                 "
     " };                                                         "
     " s / n                                                      " },
   { "first_spike",
     " var at := -1;                                              "
     " for (var i := 1; i < readings[]; i += 1)                   "
     " {                                                          "
     "    if (abs(readings[i] - readings[i - 1]) > spike)         "
     "    {                                                       "
     "       at := i;                                             "
     "       break;                                               "
     "    }                                                       "
     " };                                                         "
     " at                                                         " },
   { "header_check",
     " if (gain != gain) return [0, 'gain missing'];              "
     " if (gain <= 0)    return [1, 'gain not positive'];         "
     " gain * offset                                              " },
   { "smooth_depth",
     " smooth(readings[0], depth)                                 " }
};

int main(int argc, char* argv[])
{
   const std::size_t n_readings = 2048;
   const int evals = (argc > 1) ? std::atoi(argv[1]) : 200;

   std::vector<T> readings(n_readings);
   T lo = -40, hi = 85, spike = 30, gain = 1.25, offset = 0.5, depth = 14;

   exprtk::symbol_table<T> symbols;
   symbols.add_vector  ("readings", readings);
   symbols.add_variable("lo"      , lo      );
   symbols.add_variable("hi"      , hi      );
   symbols.add_variable("spike"   , spike   );
   symbols.add_variable("gain"    , gain    );
   symbols.add_variable("offset"  , offset  );
   symbols.add_variable("depth"   , depth   );
   symbols.add_constants();

   typedef exprtk::function_compositor<T> compositor_t;
   typedef compositor_t::function         function_t;

   compositor_t compositor;
   compositor.add_auxiliary_symtab(symbols);
   compositor.add(
      function_t("smooth")
      .var("x").var("d")
      .expression(
         " var lhs := x * 0.5;                                     "
         " var rhs := x * 0.25;                                    "
         " if (d <= 0) x; else smooth(lhs, d - 1) + smooth(rhs, d - 2); "));

   for (int batch = 0; batch < 2; ++batch)
   {
      const bool dirty = (batch == 1);

      for (std::size_t i = 0; i < n_readings; ++i)
      {
         readings[i] = 20.0 + 5.0 * std::sin(i * 0.01);

         if (dirty)
         {
            if (0 == (i % 5))
               readings[i] = std::numeric_limits<T>::quiet_NaN();
            else if (0 == (i % 11))
               readings[i] = 120.0;
         }
      }

      gain = dirty ? std::numeric_limits<T>::quiet_NaN() : 1.25;

      std::printf("--- %s batch ---\n", dirty ? "dirty" : "clean");

      for (std::size_t r = 0; r < sizeof(rules) / sizeof(rules[0]); ++r)
      {
         exprtk::expression<T> expression;
         expression.register_symbol_table(compositor.symbol_table());
         expression.register_symbol_table(symbols);

         exprtk::parser<T> parser;

         if (!parser.compile(rules[r].text, expression))
         {
            std::printf("%-14s compile error: %s\n", rules[r].name, parser.error().c_str());
            return 1;
         }

         T result = expression.value();

         const unsigned long a0 = g_allocs;
         const double        t0 = cpu_seconds();

         for (int k = 0; k < evals; ++k)
         {
            result = expression.value();
         }

         const double        t1 = cpu_seconds();
         const unsigned long a1 = g_allocs;

         std::printf("%-14s result=%-12.6g cpu/eval=%10.2f us   allocs/eval=%10.1f\n",
                     rules[r].name, result,
                     (t1 - t0) * 1e6 / evals,
                     static_cast<double>(a1 - a0) / evals);
      }
   }

   return 0;
}
