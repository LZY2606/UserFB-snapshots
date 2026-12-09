/*
 * Parse a YAML file through a read handler that hands the parser at most
 * N bytes per call, the way a socket or a pipe would.
 *
 *   run-chunked <file> [N]
 *
 * Events (with start/end marks) go to stdout; a summary line with the
 * process peak RSS goes to stderr.
 */

#include <yaml.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

typedef struct {
    FILE *file;
    size_t chunk;
} chunked_input_t;

static int
read_chunk(void *data, unsigned char *buffer, size_t size, size_t *size_read)
{
    chunked_input_t *input = data;
    if (input->chunk && size > input->chunk)
        size = input->chunk;
    *size_read = fread(buffer, 1, size, input->file);
    return !ferror(input->file);
}

static void
print_mark(yaml_mark_t mark)
{
    printf(" (%lu,%lu,%lu)", (unsigned long)mark.index,
            (unsigned long)mark.line, (unsigned long)mark.column);
}

static void
print_value(const yaml_char_t *value, size_t length)
{
    size_t i;
    for (i = 0; i < length; i++) {
        switch (value[i]) {
            case '\\': fputs("\\\\", stdout); break;
            case '\n': fputs("\\n", stdout); break;
            case '\t': fputs("\\t", stdout); break;
            case '\r': fputs("\\r", stdout); break;
            default: putchar(value[i]);
        }
    }
}

int
main(int argc, char *argv[])
{
    chunked_input_t input;
    yaml_parser_t parser;
    yaml_event_t event;
    unsigned long events = 0;
    struct rusage usage;
    int done = 0, ok = 1;

    if (argc < 2) {
        fprintf(stderr, "usage: %s <file> [chunk-bytes]\n", argv[0]);
        return 2;
    }
    input.file = fopen(argv[1], "rb");
    if (!input.file) {
        perror(argv[1]);
        return 2;
    }
    input.chunk = argc > 2 ? (size_t)strtoul(argv[2], NULL, 10) : 0;

    yaml_parser_initialize(&parser);
    yaml_parser_set_input(&parser, read_chunk, &input);

    while (!done) {
        if (!yaml_parser_parse(&parser, &event)) {
            if (parser.error == YAML_READER_ERROR)
                printf("ERROR reader: %s at offset %lu\n", parser.problem,
                        (unsigned long)parser.problem_offset);
            else
                printf("ERROR %s: %s line %lu column %lu\n",
                        parser.context ? parser.context : "",
                        parser.problem ? parser.problem : "",
                        (unsigned long)parser.problem_mark.line + 1,
                        (unsigned long)parser.problem_mark.column + 1);
            ok = 0;
            break;
        }
        events ++;
        switch (event.type) {
            case YAML_STREAM_START_EVENT: printf("+STR"); break;
            case YAML_STREAM_END_EVENT: printf("-STR"); break;
            case YAML_DOCUMENT_START_EVENT: printf("+DOC"); break;
            case YAML_DOCUMENT_END_EVENT: printf("-DOC"); break;
            case YAML_MAPPING_START_EVENT: printf("+MAP"); break;
            case YAML_MAPPING_END_EVENT: printf("-MAP"); break;
            case YAML_SEQUENCE_START_EVENT: printf("+SEQ"); break;
            case YAML_SEQUENCE_END_EVENT: printf("-SEQ"); break;
            case YAML_ALIAS_EVENT: printf("=ALI *%s", event.data.alias.anchor); break;
            case YAML_SCALAR_EVENT:
                printf("=VAL %d ", (int)event.data.scalar.style);
                print_value(event.data.scalar.value, event.data.scalar.length);
                break;
            default: break;
        }
        print_mark(event.start_mark);
        print_mark(event.end_mark);
        putchar('\n');
        done = (event.type == YAML_STREAM_END_EVENT);
        yaml_event_delete(&event);
    }

    yaml_parser_delete(&parser);
    fclose(input.file);

    getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    fprintf(stderr, "events=%lu max_rss_kib=%ld\n", events, (long)(usage.ru_maxrss / 1024));
#else
    fprintf(stderr, "events=%lu max_rss_kib=%ld\n", events, (long)usage.ru_maxrss);
#endif
    return ok ? 0 : 1;
}
