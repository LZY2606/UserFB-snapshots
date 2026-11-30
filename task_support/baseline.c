#include <webvtt/parser.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct parsed {
    unsigned count;
    unsigned errors;
};

static void cue(void *context, webvtt_cue *item)
{
    struct parsed *result = context;
    ++result->count;
    assert(item->from == 1500 && item->until == 3500);
    assert(!strcmp(webvtt_string_text(&item->id), "lower-third"));
    assert(strstr(webvtt_string_text(&item->body), "Replay"));
    webvtt_release_cue(&item);
}

static int error(void *context, webvtt_uint line, webvtt_uint col, webvtt_error err)
{
    (void)line;
    (void)col;
    (void)err;
    struct parsed *result = context;
    ++result->errors;
    return 0;
}

int main(void)
{
    const char fixture[] = "WEBVTT\r\n\r\nlower-third\r\n00:01.500 --> 00:03.500\r\n"
                           "Replay <00:02.000><i>angle 2</i>\r\n\r\n";
    struct parsed result = {0};
    webvtt_parser parser = 0;
    assert(webvtt_create_parser(cue, error, &result, &parser) == WEBVTT_SUCCESS);
    for (size_t i = 0; i < strlen(fixture); i++)
        assert(!WEBVTT_FAILED(webvtt_parse_chunk(parser, fixture + i, 1)));
    assert(!WEBVTT_FAILED(webvtt_finish_parsing(parser)));
    webvtt_delete_parser(parser);
    assert(result.count == 1 && result.errors == 0);
    puts("WEBVTT_STREAM_CUE chunk_bytes=1 start_ms=1500 end_ms=3500");
}
