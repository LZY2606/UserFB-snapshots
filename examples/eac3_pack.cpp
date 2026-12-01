/*****************************************************************
|
|    Example: pack an E-AC-3 broadcast elementary stream into MP4
|
|    This is the production-shaped entry point used by the task
|    regression tests: it feeds AP4_Eac3AccessUnitParser, writes each
|    complete access unit as one MP4 sample and builds the aggregated
|    dec3 sample description through the AP4 core classes.
|
|    It is intentionally a function (no main()) so it can be linked into
|    the task test driver alongside tests/eac3_access_units.cpp.
|
****************************************************************/

#include "Ap4.h"
#include "Ap4Eac3AccessUnitParser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*----------------------------------------------------------------------
|   eac3_pack_example
|
|   Pack the E-AC-3 file at input_path into the MP4 file output_path.
|   Returns 0 on success, non-zero on any open/parse/mux/write failure.
+---------------------------------------------------------------------*/
int
eac3_pack_example(const char* input_path, const char* output_path)
{
    if (input_path == NULL || output_path == NULL) {
        return 2;
    }

    /* open the elementary input */
    AP4_ByteStream* input = NULL;
    AP4_Result result = AP4_FileByteStream::Create(input_path,
                                                 AP4_FileByteStream::STREAM_MODE_READ,
                                                 input);
    if (AP4_FAILED(result)) {
        fprintf(stderr, "eac3_pack: cannot open input '%s' (%d)\n", input_path, result);
        return 1;
    }

    /* spool the sample payload to a temporary file next to the output;
       the samples reference this stream until the MP4 has been written */
    char spool_path[2048];
    if ((size_t)snprintf(spool_path, sizeof(spool_path), "%s.eac3spool", output_path)
        >= sizeof(spool_path)) {
        input->Release();
        return 2;
    }
    AP4_ByteStream* spool = NULL;
    result = AP4_FileByteStream::Create(spool_path,
                                         AP4_FileByteStream::STREAM_MODE_WRITE,
                                         spool);
    if (AP4_FAILED(result)) {
        fprintf(stderr, "eac3_pack: cannot create spool '%s' (%d)\n", spool_path, result);
        input->Release();
        return 1;
    }

    AP4_Movie*                 movie = new AP4_Movie(0, 0, 0, 0);
    AP4_SyntheticSampleTable*   table = new AP4_SyntheticSampleTable();
    AP4_Eac3AccessUnitParser   parser;
    AP4_Eac3AccessUnit         unit;

    AP4_UI32 sample_rate       = 0;
    AP4_Cardinal sample_count  = 0;
    AP4_UI32 max_data_rate     = 0;
    AP4_Array<AP4_Dec3Atom::SubStream> topology;
    unsigned int channel_count = 2;
    bool         topology_captured = false;

    AP4_UI08 read_buffer[65536];
    int rc = 0;

    for (;;) {
        result = parser.FindAccessUnit(unit);
        if (AP4_SUCCEEDED(result)) {
            AP4_Size unit_size = unit.m_Data.GetDataSize();

            if (!topology_captured) {
                topology_captured = true;
                sample_rate = unit.m_SampleRate;
                topology = unit.m_SubStreams;
                if (topology.ItemCount() > 0) {
                    const AP4_Dec3Atom::SubStream& i0 = topology[0];
                    channel_count = GLOBAL_CHANNEL_ARY[i0.acmod & 0x7] + i0.lfeon;
                }
            }

            AP4_UI32 unit_data_rate = 0;
            result = AP4_Eac3AccessUnitParser::ComputeDataRate(unit_size,
                                                               unit.m_SampleRate,
                                                               unit_data_rate);
            if (AP4_FAILED(result)) {
                fprintf(stderr, "eac3_pack: data_rate overflow for unit %u\n", sample_count);
                rc = 20;
                break;
            }
            if (unit_data_rate > max_data_rate) max_data_rate = unit_data_rate;

            AP4_Position position = 0;
            spool->Tell(position);
            result = spool->Write(unit.m_Data.GetData(), unit_size);
            if (AP4_FAILED(result)) {
                fprintf(stderr, "eac3_pack: spool write failed (%d)\n", result);
                rc = 21;
                break;
            }

            result = table->AddSample(*spool,
                                      position,
                                      unit_size,
                                      unit.m_Duration,
                                      0,
                                      0, 0, true);
            if (AP4_FAILED(result)) {
                fprintf(stderr, "eac3_pack: AddSample failed (%d)\n", result);
                rc = 22;
                break;
            }
            ++sample_count;
            continue;
        }

        if (result == AP4_ERROR_EOS) {
            break;
        }
        if (result == AP4_ERROR_CORRUPTED_BITSTREAM) {
            fprintf(stderr, "eac3_pack: corrupted E-AC-3 stream '%s'\n", input_path);
            rc = 23;
            break;
        }
        if (result != AP4_ERROR_NOT_ENOUGH_DATA) {
            fprintf(stderr, "eac3_pack: parser failed (%d)\n", result);
            rc = 24;
            break;
        }

        AP4_Size to_read = parser.GetBytesFree();
        if (to_read > sizeof(read_buffer)) to_read = (AP4_Size)sizeof(read_buffer);
        AP4_Size bytes_read = 0;
        result = input->ReadPartial(read_buffer, to_read, bytes_read);
        if (AP4_SUCCEEDED(result)) {
            AP4_Size to_feed = bytes_read;
            result = parser.Feed(read_buffer, &to_feed, 0);
            if (AP4_FAILED(result)) {
                fprintf(stderr, "eac3_pack: Feed failed (%d)\n", result);
                rc = 25;
                break;
            }
        } else if (result == AP4_ERROR_EOS) {
            parser.Feed(NULL, NULL, AP4_BITSTREAM_FLAG_EOS);
        } else {
            fprintf(stderr, "eac3_pack: read failed (%d)\n", result);
            rc = 26;
            break;
        }
    }

    input->Release();

    if (rc == 0 && (sample_count == 0 || !topology_captured)) {
        fprintf(stderr, "eac3_pack: no complete access unit in '%s'\n", input_path);
        rc = 27;
    }

    if (rc == 0) {
        /* aggregated dec3 box: all independent substream entries */
        AP4_Dec3Atom* dec3_atom = new AP4_Dec3Atom(max_data_rate, topology, 0);
        AP4_Eac3SampleDescription* sample_description =
            new AP4_Eac3SampleDescription(sample_rate,
                                          16,
                                          (AP4_UI16)channel_count,
                                          dec3_atom);
        delete dec3_atom; /* the sample description keeps its own copy */
        table->AddSampleDescription(sample_description);

        AP4_Track* track = new AP4_Track(AP4_Track::TYPE_AUDIO,
                                          table,
                                          0,                          /* track id */
                                          sample_rate,                /* movie timescale */
                                          (AP4_UI64)sample_count * 1536,
                                          sample_rate,                /* media timescale */
                                          (AP4_UI64)sample_count * 1536,
                                          "und",
                                          0, 0);

        /* media-time-zero edit list, matching mp4mux */
        AP4_ContainerAtom* edts = new AP4_ContainerAtom(AP4_ATOM_TYPE_EDTS);
        AP4_ElstAtom* elst = new AP4_ElstAtom();
        AP4_ElstEntry elst_entry((AP4_UI64)sample_count * 1536, 0, 1);
        elst->AddEntry(elst_entry);
        edts->AddChild(elst);
        track->UseTrakAtom()->AddChild(edts, 1);

        movie->AddTrack(track);

        AP4_ByteStream* output = NULL;
        result = AP4_FileByteStream::Create(output_path,
                                             AP4_FileByteStream::STREAM_MODE_WRITE,
                                             output);
        if (AP4_FAILED(result)) {
            fprintf(stderr, "eac3_pack: cannot create output '%s' (%d)\n", output_path, result);
            rc = 28;
        } else {
            AP4_Array<AP4_UI32> brands;
            brands.Append(AP4_FILE_BRAND_ISOM);
            brands.Append(AP4_FILE_BRAND_MP42);

            {
                AP4_File file(movie);
                file.SetFileType(AP4_FILE_BRAND_MP42, 1, &brands[0], brands.ItemCount());
                result = AP4_FileWriter::Write(file, *output);
                if (AP4_FAILED(result)) {
                    fprintf(stderr, "eac3_pack: MP4 write failed (%d)\n", result);
                    rc = 29;
                }
            } /* AP4_File deletes the movie (and the track/table/samples) */
            output->Release();
        }
    } else {
        /* failure before the movie took ownership of the table */
        delete table;
        delete movie;
    }

    /* release the spool Create reference; sample references were released
       with the table (success: via the AP4_File destructor chain) */
    spool->Release();
    remove(spool_path);

    return rc;
}
