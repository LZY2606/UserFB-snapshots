/*
 * DistrhoPluginInfo.h for the sample-accurate segmentation test plugin, feature ENABLED.
 */

#ifndef DISTRHO_PLUGIN_INFO_H_INCLUDED
#define DISTRHO_PLUGIN_INFO_H_INCLUDED

#define DISTRHO_PLUGIN_BRAND   "DPF"
#define DISTRHO_PLUGIN_NAME    "SegmentedTestOn"
#define DISTRHO_PLUGIN_URI     "http://distrho.sf.net/tests/SegmentedTestOn"
#define DISTRHO_PLUGIN_CLAP_ID "studio.kx.distrho.tests.segmented-on"

#define DISTRHO_PLUGIN_BRAND_ID  Dstr
#define DISTRHO_PLUGIN_UNIQUE_ID dSt1

#define DISTRHO_PLUGIN_HAS_UI      0
#define DISTRHO_PLUGIN_IS_RT_SAFE  1
#define DISTRHO_PLUGIN_NUM_INPUTS  1
#define DISTRHO_PLUGIN_NUM_OUTPUTS 1
#define DISTRHO_PLUGIN_WANT_MIDI_INPUT  1
#define DISTRHO_PLUGIN_WANT_MIDI_OUTPUT 1
#define DISTRHO_PLUGIN_WANT_TIMEPOS 1
#define DISTRHO_PLUGIN_WANT_STATE   1
#define DISTRHO_PLUGIN_WANT_FULL_STATE 1

// Opt in to sample-accurate, block-splitting VST3 parameter handling.
#define DISTRHO_PLUGIN_VST3_SAMPLE_ACCURATE_PARAMETERS 1

#endif // DISTRHO_PLUGIN_INFO_H_INCLUDED
