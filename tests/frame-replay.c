/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Replays a captured Modbus TCP client byte stream against a libmodbus server
 * running on one end of a local socket pair, then reports what the server
 * answered.
 *
 * Capture format: text file, one request ADU per line written as hex bytes
 * (spaces allowed). Lines are concatenated as-is, the server only sees the raw
 * byte stream, exactly like on a real TCP connection where the client
 * pipelines its requests.
 *
 * Usage: frame-replay [-r] capture.hex
 *   -r  also print the raw response stream and the final data tables
 */

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <modbus.h>

#define NB_BITS            64
#define NB_INPUT_BITS      32
#define NB_REGISTERS       64
#define NB_INPUT_REGISTERS 32

#define MAX_REQUESTS 4096

static long msg_received(void)
{
    struct rusage ru;

    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_msgrcv;
}

static double now(void)
{
    struct timeval tv;

    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c = tolower(c);
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static void fill_mapping(modbus_mapping_t *mb)
{
    int i;

    for (i = 0; i < NB_BITS; i++)
        mb->tab_bits[i] = (i % 3 == 0) ? ON : OFF;
    for (i = 0; i < NB_INPUT_BITS; i++)
        mb->tab_input_bits[i] = (i % 2 == 0) ? ON : OFF;
    for (i = 0; i < NB_REGISTERS; i++)
        mb->tab_registers[i] = (uint16_t) (0x1000 + i * 7);
    for (i = 0; i < NB_INPUT_REGISTERS; i++)
        mb->tab_input_registers[i] = (uint16_t) (0x2000 + i);
}

static void set_big_buffers(int s)
{
    int size = 4 * 1024 * 1024;

    setsockopt(s, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
}

int main(int argc, char *argv[])
{
    const char *path;
    int raw = 0;
    FILE *f;
    char line[4096];
    uint8_t *stream;
    size_t stream_len = 0, stream_cap = 65536;
    int tids[MAX_REQUESTS];
    int answered[MAX_REQUESTS];
    int nb_requests = 0;
    int sv[2];
    modbus_t *ctx;
    modbus_mapping_t *mb;
    uint8_t query[MODBUS_TCP_MAX_ADU_LENGTH];
    long rcv_before, rcv_after;
    double t0, t1;
    int stop_errno = 0;
    uint8_t *rsp;
    size_t rsp_len = 0, rsp_cap = 1 << 20;
    size_t pos;
    int nb_responses = 0;
    int i;

    if (argc == 3 && strcmp(argv[1], "-r") == 0) {
        raw = 1;
        path = argv[2];
    } else if (argc == 2) {
        path = argv[1];
    } else {
        fprintf(stderr, "Usage: %s [-r] capture.hex\n", argv[0]);
        return 2;
    }

    f = fopen(path, "r");
    if (f == NULL) {
        perror(path);
        return 2;
    }
    stream = malloc(stream_cap);
    while (fgets(line, sizeof(line), f) != NULL) {
        size_t start = stream_len;
        int hi = -1;
        char *p;

        for (p = line; *p; p++) {
            int v = hexval((unsigned char) *p);
            if (v < 0)
                continue;
            if (hi < 0) {
                hi = v;
                continue;
            }
            if (stream_len == stream_cap) {
                stream_cap *= 2;
                stream = realloc(stream, stream_cap);
            }
            stream[stream_len++] = (uint8_t) ((hi << 4) | v);
            hi = -1;
        }
        if (stream_len > start && nb_requests < MAX_REQUESTS) {
            tids[nb_requests] =
                (stream_len - start >= 2) ? (stream[start] << 8) | stream[start + 1] : -1;
            answered[nb_requests] = 0;
            nb_requests++;
        }
    }
    fclose(f);

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1) {
        perror("socketpair");
        return 2;
    }
    set_big_buffers(sv[0]);
    set_big_buffers(sv[1]);

    /* The whole client side is queued before the server starts reading */
    for (pos = 0; pos < stream_len;) {
        ssize_t w = write(sv[1], stream + pos, stream_len - pos);
        if (w <= 0) {
            perror("write");
            return 2;
        }
        pos += (size_t) w;
    }
    shutdown(sv[1], SHUT_WR);

    ctx = modbus_new_tcp("127.0.0.1", 502);
    mb = modbus_mapping_new_start_address(
        0, NB_BITS, 0, NB_INPUT_BITS, 0, NB_REGISTERS, 0, NB_INPUT_REGISTERS);
    if (ctx == NULL || mb == NULL) {
        fprintf(stderr, "Unable to allocate libmodbus context or mapping\n");
        return 2;
    }
    fill_mapping(mb);
    modbus_set_socket(ctx, sv[0]);

    t0 = now();
    rcv_before = msg_received();
    for (;;) {
        int rc = modbus_receive(ctx, query);
        if (rc == -1) {
            stop_errno = errno;
            break;
        }
        if (rc > 0)
            modbus_reply(ctx, query, rc, mb);
    }
    rcv_after = msg_received();
    t1 = now();

    modbus_set_socket(ctx, -1);
    close(sv[0]);

    rsp = malloc(rsp_cap);
    for (;;) {
        ssize_t r = recv(sv[1], rsp + rsp_len, rsp_cap - rsp_len, 0);
        if (r <= 0)
            break;
        rsp_len += (size_t) r;
        if (rsp_len == rsp_cap) {
            rsp_cap *= 2;
            rsp = realloc(rsp, rsp_cap);
        }
    }
    close(sv[1]);

    for (pos = 0; pos + 7 <= rsp_len;) {
        int tid = (rsp[pos] << 8) | rsp[pos + 1];
        int len = (rsp[pos + 4] << 8) | rsp[pos + 5];
        int fc = (pos + 7 < rsp_len) ? rsp[pos + 7] : -1;

        nb_responses++;
        if (fc >= 0x80 && pos + 8 < rsp_len)
            printf("rsp tid=%04X fc=%02X exception=%02X\n", tid, fc, rsp[pos + 8]);
        else
            printf("rsp tid=%04X fc=%02X ok\n", tid, fc);
        for (i = 0; i < nb_requests; i++) {
            if (tids[i] == tid && !answered[i]) {
                answered[i] = 1;
                break;
            }
        }
        pos += 6 + (size_t) len;
    }

    printf("unanswered:");
    for (i = 0; i < nb_requests; i++) {
        if (!answered[i])
            printf(" %04X", tids[i] & 0xFFFF);
    }
    printf("\n");

    if (raw) {
        printf("raw ");
        for (pos = 0; pos < rsp_len; pos++)
            printf("%02X", rsp[pos]);
        printf("\nregisters ");
        for (i = 0; i < NB_REGISTERS; i++)
            printf("%04X", mb->tab_registers[i]);
        printf("\ncoils ");
        for (i = 0; i < NB_BITS; i++)
            printf("%d", mb->tab_bits[i] ? 1 : 0);
        printf("\n");
    }

    printf("requests=%d responses=%d recv_calls=%ld recv_per_request=%.3f "
           "elapsed=%.3fs stop=%s\n",
           nb_requests,
           nb_responses,
           rcv_after - rcv_before,
           nb_requests ? (double) (rcv_after - rcv_before) / nb_requests : 0.0,
           t1 - t0,
           stop_errno == ECONNRESET ? "eof" : modbus_strerror(stop_errno));

    modbus_mapping_free(mb);
    modbus_free(ctx);
    free(stream);
    free(rsp);
    return 0;
}
