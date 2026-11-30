/*
** Example : stream a 4097 frame stereo signal through the
** SRC_HALFBAND_DECIMATE converter at ratio 1/16 and write the
** resulting 257 frames of float32 little endian audio to the file
** named by the first command line argument.
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include "samplerate.h"

#define CHANNELS        2
#define INPUT_FRAMES    4097
#define DECIMATE_FACTOR 16
#define OUTPUT_FRAMES   257     /* ceil (4097 / 16) */

#define INPUT_CHUNK     97
#define OUTPUT_CHUNK    13

#ifndef M_PI
#define M_PI            3.14159265358979323846
#endif

int
main (int argc, char **argv)
{   static float input [INPUT_FRAMES * CHANNELS] ;
    static float output [OUTPUT_FRAMES * CHANNELS] ;
    float out_chunk [OUTPUT_CHUNK * CHANNELS] ;
    SRC_STATE *state ;
    SRC_DATA data ;
    FILE *file ;
    long in_pos = 0, out_pos = 0 ;
    int k, error ;

    if (argc != 2)
    {   fprintf (stderr, "usage : %s <output file>\n", argv [0]) ;
        return 1 ;
        } ;

    /* Synthetic stereo PCM : a slow sine on the left channel and a
    ** quieter, faster cosine on the right. */
    for (k = 0 ; k < INPUT_FRAMES ; k++)
    {   input [k * CHANNELS] = (float) (0.8 * sin (2.0 * M_PI * 0.005 * k)) ;
        input [k * CHANNELS + 1] = (float) (0.5 * cos (2.0 * M_PI * 0.013 * k)) ;
        } ;

    if ((state = src_new (SRC_HALFBAND_DECIMATE, CHANNELS, &error)) == NULL)
    {   fprintf (stderr, "src_new failed : %s\n", src_strerror (error)) ;
        return 1 ;
        } ;

    /* Stream the input through in small chunks, collecting the
    ** decimated output in equally small output slots. */
    while (in_pos < INPUT_FRAMES)
    {   long block = INPUT_FRAMES - in_pos ;
        if (block > INPUT_CHUNK)
            block = INPUT_CHUNK ;

        data.data_in = input + in_pos * CHANNELS ;
        data.input_frames = block ;
        data.data_out = out_chunk ;
        data.output_frames = OUTPUT_CHUNK ;
        data.end_of_input = (in_pos + block == INPUT_FRAMES) ;
        data.src_ratio = 1.0 / DECIMATE_FACTOR ;

        if ((error = src_process (state, &data)) != 0)
        {   fprintf (stderr, "src_process failed : %s\n", src_strerror (error)) ;
            src_delete (state) ;
            return 1 ;
            } ;

        in_pos += data.input_frames_used ;

        if (out_pos + data.output_frames_gen > OUTPUT_FRAMES)
        {   fprintf (stderr, "too much output generated.\n") ;
            src_delete (state) ;
            return 1 ;
            } ;
        for (k = 0 ; k < data.output_frames_gen * CHANNELS ; k++)
            output [out_pos * CHANNELS + k] = out_chunk [k] ;
        out_pos += data.output_frames_gen ;
        } ;

    /* Drain whatever the cascade still holds. */
    for (;;)
    {   data.data_in = NULL ;
        data.input_frames = 0 ;
        data.data_out = out_chunk ;
        data.output_frames = OUTPUT_CHUNK ;
        data.end_of_input = 1 ;
        data.src_ratio = 1.0 / DECIMATE_FACTOR ;

        if ((error = src_process (state, &data)) != 0)
        {   fprintf (stderr, "drain failed : %s\n", src_strerror (error)) ;
            src_delete (state) ;
            return 1 ;
            } ;
        if (data.output_frames_gen == 0)
            break ;
        if (out_pos + data.output_frames_gen > OUTPUT_FRAMES)
        {   fprintf (stderr, "too much output generated while draining.\n") ;
            src_delete (state) ;
            return 1 ;
            } ;
        for (k = 0 ; k < data.output_frames_gen * CHANNELS ; k++)
            output [out_pos * CHANNELS + k] = out_chunk [k] ;
        out_pos += data.output_frames_gen ;
        } ;

    src_delete (state) ;

    if (out_pos != OUTPUT_FRAMES)
    {   fprintf (stderr, "expected %d output frames, got %ld.\n", OUTPUT_FRAMES, out_pos) ;
        return 1 ;
        } ;

    if ((file = fopen (argv [1], "wb")) == NULL)
    {   fprintf (stderr, "cannot open '%s' for writing.\n", argv [1]) ;
        return 1 ;
        } ;
    if (fwrite (output, sizeof (float), OUTPUT_FRAMES * CHANNELS, file) != OUTPUT_FRAMES * CHANNELS)
    {   fprintf (stderr, "short write to '%s'.\n", argv [1]) ;
        fclose (file) ;
        return 1 ;
        } ;
    fclose (file) ;

    printf ("decimate_example : wrote %ld frames (%d channels) to '%s'.\n",
            out_pos, CHANNELS, argv [1]) ;

    return 0 ;
} /* main */
