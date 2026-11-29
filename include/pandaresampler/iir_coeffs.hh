// This Source Code Form is licensed MPL-2.0: http://mozilla.org/MPL/2.0
//
// IIR halfband coefficient tables for the factor-2 polyphase resamplers.
//
// This is the single source of truth for the IIR coefficients: the regular
// Resampler2 IIR implementation and the periodic boundary machinery
// (PeriodicPlan) both include this header, so there is exactly one set of
// production coefficients and one set of associated group delays.
#ifndef __PANDA_RESAMPLER_IIR_COEFFS_HH__
#define __PANDA_RESAMPLER_IIR_COEFFS_HH__

#include <array>
#include <cstdint>
#include "pandaresampler.hh"

namespace PandaResampler {

// START generated code
constexpr std::array<double,3> iir_coeffs2_8 = {
  0.13533476491166646,
  0.44459059808236606,
  0.80006724816152464,
};
constexpr std::array<double,2> iir_coeffs4_8 = {
  0.12564829488677751,
  0.56413565549879052,
};
constexpr std::array<double,1> iir_coeffs8_8 = {
  0.34210403268814876,
};

constexpr std::array<double,5> iir_coeffs2_12 = {
  0.057369561854075074,
  0.2095436081316879,
  0.41352768544651608,
  0.6351349011042412,
  0.86943780167618079,
};
constexpr std::array<double,3> iir_coeffs4_12 = {
  0.063242386110162196,
  0.26520245698601469,
  0.66713594063634607,
};
constexpr std::array<double,2> iir_coeffs8_12 = {
  0.11010398332301433,
  0.53640535169046299,
};

constexpr std::array<double,6> iir_coeffs2_16 = {
  0.041451595119442179,
  0.15510356876083609,
  0.31565680487417447,
  0.49770230748789734,
  0.68754139898746236,
  0.88864894857989574,
};
constexpr std::array<double,3> iir_coeffs4_16 = {
  0.063242386110162196,
  0.26520245698601469,
  0.66713594063634607,
};
constexpr std::array<double,2> iir_coeffs8_16 = {
  0.11010398332301433,
  0.53640535169046299,
};

constexpr std::array<double,8> iir_coeffs2_20 = {
  0.024474822059978408,
  0.094054346501929856,
  0.19872162695194262,
  0.32597599445882591,
  0.46482603848881743,
  0.60862663328164524,
  0.75647898374965283,
  0.91392075106875681,
};
constexpr std::array<double,4> iir_coeffs4_20 = {
  0.03806054747623356,
  0.15621232623983866,
  0.37118048037198415,
  0.73087698794653666,
};
constexpr std::array<double,3> iir_coeffs8_20 = {
  0.054591151801747943,
  0.23954799102035762,
  0.64335720472138391,
};

constexpr std::array<double,9> iir_coeffs2_24 = {
  0.01964694276744065,
  0.076088803821783499,
  0.16263241326637887,
  0.27042251375210281,
  0.39083229614395837,
  0.51740920918216626,
  0.6470358330763375,
  0.7804624622392915,
  0.92268241849452293,
};
constexpr std::array<double,5> iir_coeffs4_24 = {
  0.025414320818611134,
  0.10332655701804375,
  0.24011358015046655,
  0.45161232259950512,
  0.77416388521132473,
};
constexpr std::array<double,3> iir_coeffs8_24 = {
  0.054591151801747943,
  0.23954799102035762,
  0.64335720472138391,
};
// END generated code

/* Returns the number of allpass stages (hiir coefficients) for a stage. */
static inline unsigned
iir_stage_ncoefs (unsigned stage_ratio, unsigned precision)
{
  switch (precision)
    {
      case Resampler2::PREC_48DB:
        return stage_ratio == 2 ? 3 : stage_ratio == 4 ? 2 : 1;
      case Resampler2::PREC_96DB:
        return stage_ratio == 2 ? 6 : stage_ratio == 4 ? 3 : 2;
      case Resampler2::PREC_144DB:
        return stage_ratio == 2 ? 9 : stage_ratio == 4 ? 5 : 3;
      default:
        return 0;
    }
}

/* Coefficients for the IIR halfband stage selected by stage_ratio
 * (2/4/8) and precision; nullptr if the combination is not supported.
 */
static inline const double *
iir_stage_coeffs (unsigned stage_ratio, unsigned precision)
{
  // START generated code
  if (stage_ratio == 2 && precision == Resampler2::PREC_48DB)
    return iir_coeffs2_8.data();
  if (stage_ratio == 4 && precision == Resampler2::PREC_48DB)
    return iir_coeffs4_8.data();
  if (stage_ratio == 8 && precision == Resampler2::PREC_48DB)
    return iir_coeffs8_8.data();

  if (stage_ratio == 2 && precision == Resampler2::PREC_72DB)
    return iir_coeffs2_12.data();
  if (stage_ratio == 4 && precision == Resampler2::PREC_72DB)
    return iir_coeffs4_12.data();
  if (stage_ratio == 8 && precision == Resampler2::PREC_72DB)
    return iir_coeffs8_12.data();

  if (stage_ratio == 2 && precision == Resampler2::PREC_96DB)
    return iir_coeffs2_16.data();
  if (stage_ratio == 4 && precision == Resampler2::PREC_96DB)
    return iir_coeffs4_16.data();
  if (stage_ratio == 8 && precision == Resampler2::PREC_96DB)
    return iir_coeffs8_16.data();

  if (stage_ratio == 2 && precision == Resampler2::PREC_120DB)
    return iir_coeffs2_20.data();
  if (stage_ratio == 4 && precision == Resampler2::PREC_120DB)
    return iir_coeffs4_20.data();
  if (stage_ratio == 8 && precision == Resampler2::PREC_120DB)
    return iir_coeffs8_20.data();

  if (stage_ratio == 2 && precision == Resampler2::PREC_144DB)
    return iir_coeffs2_24.data();
  if (stage_ratio == 4 && precision == Resampler2::PREC_144DB)
    return iir_coeffs4_24.data();
  if (stage_ratio == 8 && precision == Resampler2::PREC_144DB)
    return iir_coeffs8_24.data();
  // END generated code
  return nullptr;
}

/* Group delay of the stage, in input-rate samples of that stage. */
static inline double
iir_stage_group_delay (unsigned stage_ratio, unsigned precision)
{
  // START generated code
  if (stage_ratio == 2 && precision == Resampler2::PREC_48DB)
    return 1.749694;
  if (stage_ratio == 4 && precision == Resampler2::PREC_48DB)
    return 1.554290;
  if (stage_ratio == 8 && precision == Resampler2::PREC_48DB)
    return 0.980631;

  if (stage_ratio == 2 && precision == Resampler2::PREC_72DB)
    return 2.758511;
  if (stage_ratio == 4 && precision == Resampler2::PREC_72DB)
    return 2.162389;
  if (stage_ratio == 8 && precision == Resampler2::PREC_72DB)
    return 1.603448;

  if (stage_ratio == 2 && precision == Resampler2::PREC_96DB)
    return 3.258518;
  if (stage_ratio == 4 && precision == Resampler2::PREC_96DB)
    return 2.162389;
  if (stage_ratio == 8 && precision == Resampler2::PREC_96DB)
    return 1.603448;

  if (stage_ratio == 2 && precision == Resampler2::PREC_120DB)
    return 4.258575;
  if (stage_ratio == 4 && precision == Resampler2::PREC_120DB)
    return 2.771786;
  if (stage_ratio == 8 && precision == Resampler2::PREC_120DB)
    return 2.227224;

  if (stage_ratio == 2 && precision == Resampler2::PREC_144DB)
    return 4.758752;
  if (stage_ratio == 4 && precision == Resampler2::PREC_144DB)
    return 3.382479;
  if (stage_ratio == 8 && precision == Resampler2::PREC_144DB)
    return 2.227224;
  // END generated code
  return 0.0;
}

} // namespace PandaResampler

#endif /* __PANDA_RESAMPLER_IIR_COEFFS_HH__ */
