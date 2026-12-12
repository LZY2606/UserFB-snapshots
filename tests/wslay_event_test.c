/*
 * Wslay - The WebSocket Library
 *
 * Copyright (c) 2011, 2012 Tatsuhiro Tsujikawa
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE
 * LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
 * OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
 * WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#include "wslay_event_test.h"

#include <assert.h>

#include <CUnit/CUnit.h>

#include "wslay_event.h"

struct scripted_data_feed {
  uint8_t data[8192];
  uint8_t *datamark;
  uint8_t *datalimit;
  size_t feedseq[8192];
  size_t seqidx;
};

struct accumulator {
  uint8_t buf[4096];
  size_t length;
};

struct my_user_data {
  struct scripted_data_feed *df;
  struct accumulator *acc;
};

static void scripted_data_feed_init(struct scripted_data_feed *df,
                                    const uint8_t *data, size_t data_length) {
  memset(df, 0, sizeof(struct scripted_data_feed));
  if (data_length) {
    memcpy(df->data, data, data_length);
  }
  df->datamark = df->data;
  df->datalimit = df->data + data_length;
  df->feedseq[0] = data_length;
}

static ssize_t
scripted_read_callback(wslay_event_context_ptr ctx, uint8_t *data, size_t len,
                       const union wslay_event_msg_source *source, int *eof,
                       void *user_data) {
  struct scripted_data_feed *df = (struct scripted_data_feed *)source->data;
  size_t wlen = df->feedseq[df->seqidx] > len ? len : df->feedseq[df->seqidx];
  memcpy(data, df->datamark, wlen);
  df->datamark += wlen;
  if (wlen <= len) {
    ++df->seqidx;
  } else {
    df->feedseq[df->seqidx] -= wlen;
  }
  if (df->datamark == df->datalimit) {
    *eof = 1;
  }
  return wlen;
}

static ssize_t scripted_recv_callback(wslay_event_context_ptr ctx,
                                      uint8_t *data, size_t len, int flags,
                                      void *user_data) {
  struct scripted_data_feed *df = ((struct my_user_data *)user_data)->df;
  size_t wlen = df->feedseq[df->seqidx] > len ? len : df->feedseq[df->seqidx];
  memcpy(data, df->datamark, wlen);
  df->datamark += wlen;
  if (wlen <= len) {
    ++df->seqidx;
  } else {
    df->feedseq[df->seqidx] -= wlen;
  }
  return wlen;
}

static ssize_t accumulator_send_callback(wslay_event_context_ptr ctx,
                                         const uint8_t *buf, size_t len,
                                         int flags, void *user_data) {
  struct accumulator *acc = ((struct my_user_data *)user_data)->acc;
  assert(acc->length + len < sizeof(acc->buf));
  memcpy(acc->buf + acc->length, buf, len);
  acc->length += len;
  return len;
}

static ssize_t one_accumulator_send_callback(wslay_event_context_ptr ctx,
                                             const uint8_t *buf, size_t len,
                                             int flags, void *user_data) {
  struct accumulator *acc = ((struct my_user_data *)user_data)->acc;
  assert(len > 0);
  memcpy(acc->buf + acc->length, buf, 1);
  acc->length += 1;
  return 1;
}

static ssize_t fail_recv_callback(wslay_event_context_ptr ctx, uint8_t *data,
                                  size_t len, int flags, void *user_data) {
  wslay_event_set_error(ctx, WSLAY_ERR_CALLBACK_FAILURE);
  return -1;
}

static ssize_t fail_send_callback(wslay_event_context_ptr ctx,
                                  const uint8_t *buf, size_t len, int flags,
                                  void *user_data) {
  wslay_event_set_error(ctx, WSLAY_ERR_CALLBACK_FAILURE);
  return -1;
}

void test_wslay_event_send_fragmented_msg(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  const char msg[] = "Hello";
  struct scripted_data_feed df;
  struct wslay_event_fragmented_msg arg;
  const uint8_t ans[] = {0x01, 0x03, 0x48, 0x65, 0x6c, 0x80, 0x02, 0x6c, 0x6f};
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg) - 1);
  df.feedseq[0] = 3;
  df.feedseq[1] = 2;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  memset(&acc, 0, sizeof(acc));
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.source.data = &df;
  arg.read_callback = scripted_read_callback;
  CU_ASSERT(0 == wslay_event_queue_fragmented_msg(ctx, &arg));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT_EQUAL(9, acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  wslay_event_context_free(ctx);
}

void test_wslay_event_send_fragmented_msg_empty_data(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  struct scripted_data_feed df;
  struct wslay_event_fragmented_msg arg;
  const uint8_t ans[] = {0x81, 0x00};
  scripted_data_feed_init(&df, NULL, 0);
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  memset(&acc, 0, sizeof(acc));
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.source.data = &df;
  arg.read_callback = scripted_read_callback;
  CU_ASSERT(0 == wslay_event_queue_fragmented_msg(ctx, &arg));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT_EQUAL(2, acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  wslay_event_context_free(ctx);
}

void test_wslay_event_send_fragmented_msg_with_ctrl(void) {
  int i;
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  const char msg[] = "Hello";
  struct scripted_data_feed df;
  struct wslay_event_fragmented_msg arg;
  struct wslay_event_msg ctrl_arg;
  const uint8_t ans[] = {
      0x01, 0x03, 0x48, 0x65, 0x6c, /* "Hel" */
      0x89, 0x00,                   /* unmasked ping */
      0x80, 0x02, 0x6c, 0x6f        /* "lo" */
  };
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg) - 1);
  df.feedseq[0] = 3;
  df.feedseq[1] = 2;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = one_accumulator_send_callback;
  memset(&acc, 0, sizeof(acc));
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.source.data = &df;
  arg.read_callback = scripted_read_callback;
  CU_ASSERT(0 == wslay_event_queue_fragmented_msg(ctx, &arg));
  CU_ASSERT(1 == wslay_event_get_queued_msg_count(ctx));
  CU_ASSERT(0 == wslay_event_get_queued_msg_length(ctx));
  CU_ASSERT(0 == wslay_event_send(ctx));

  memset(&ctrl_arg, 0, sizeof(ctrl_arg));
  ctrl_arg.opcode = WSLAY_PING;
  ctrl_arg.msg_length = 0;
  CU_ASSERT(0 == wslay_event_queue_msg(ctx, &ctrl_arg));
  CU_ASSERT(2 == wslay_event_get_queued_msg_count(ctx));
  for (i = 0; i < 10; ++i) {
    CU_ASSERT(0 == wslay_event_send(ctx));
  }
  CU_ASSERT(0 == wslay_event_get_queued_msg_count(ctx));
  CU_ASSERT(11 == acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  wslay_event_context_free(ctx);
}

void test_wslay_event_send_fragmented_msg_with_rsv1(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  const char msg[] = "Hello";
  struct scripted_data_feed df;
  struct wslay_event_fragmented_msg arg;
  const uint8_t ans[] = {0x41, 0x03, 0x48, 0x65, 0x6c, 0x80, 0x02, 0x6c, 0x6f};
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg) - 1);
  df.feedseq[0] = 3;
  df.feedseq[1] = 2;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  memset(&acc, 0, sizeof(acc));
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);
  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.source.data = &df;
  arg.read_callback = scripted_read_callback;
  CU_ASSERT(0 ==
            wslay_event_queue_fragmented_msg_ex(ctx, &arg, WSLAY_RSV1_BIT));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT_EQUAL(9, acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  wslay_event_context_free(ctx);
}

void test_wslay_event_send_msg_with_rsv1(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  const char msg[] = "Hello";
  struct wslay_event_msg arg;
  const uint8_t ans[] = {
      0xc1, 0x05, 0x48, 0x65, 0x6c, 0x6c, 0x6f /* "Hello" */
  };

  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  memset(&acc, 0, sizeof(acc));
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);
  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.msg = (const uint8_t *)msg;
  arg.msg_length = 5;
  CU_ASSERT(0 == wslay_event_queue_msg_ex(ctx, &arg, WSLAY_RSV1_BIT));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT(7 == acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  wslay_event_context_free(ctx);
}

void test_wslay_event_send_ctrl_msg_first(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  const char msg[] = "Hello";
  struct wslay_event_msg arg;
  const uint8_t ans[] = {
      0x89, 0x00,                              /* unmasked ping */
      0x81, 0x05, 0x48, 0x65, 0x6c, 0x6c, 0x6f /* "Hello" */
  };
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  memset(&acc, 0, sizeof(acc));
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_PING;
  arg.msg_length = 0;
  CU_ASSERT(0 == wslay_event_queue_msg(ctx, &arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.msg = (const uint8_t *)msg;
  arg.msg_length = 5;
  CU_ASSERT(0 == wslay_event_queue_msg(ctx, &arg));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT(9 == acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  wslay_event_context_free(ctx);
}

void test_wslay_event_send_ctrl_msg_with_rsv1(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct wslay_event_msg arg;

  memset(&callbacks, 0, sizeof(callbacks));

  wslay_event_context_server_init(&ctx, &callbacks, NULL);
  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_PING;
  arg.msg_length = 0;
  CU_ASSERT(WSLAY_ERR_INVALID_ARGUMENT ==
            wslay_event_queue_msg_ex(ctx, &arg, WSLAY_RSV1_BIT));

  wslay_event_context_free(ctx);
}

void test_wslay_event_queue_close(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  const char msg[] = "H";
  const uint8_t ans[] = {
      0x88, 0x03, 0x03, 0xf1, 0x48 /* "H" */
  };
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  memset(&acc, 0, sizeof(acc));
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);
  CU_ASSERT(0 == wslay_event_queue_close(ctx, WSLAY_CODE_MESSAGE_TOO_BIG,
                                         (const uint8_t *)msg, 1));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT(5 == acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  CU_ASSERT(1 == wslay_event_get_close_sent(ctx));
  wslay_event_context_free(ctx);
}

void test_wslay_event_queue_close_without_code(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  const uint8_t ans[] = {0x88, 0x00};
  struct wslay_event_msg ping = {WSLAY_PING, NULL, 0};
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  memset(&acc, 0, sizeof(acc));
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);
  CU_ASSERT(0 == wslay_event_queue_msg(ctx, &ping));
  /* See that ping is not sent because close frame is queued */
  CU_ASSERT(0 == wslay_event_queue_close(ctx, 0, NULL, 0));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT(2 == acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  CU_ASSERT(1 == wslay_event_get_close_sent(ctx));
  CU_ASSERT(WSLAY_CODE_NO_STATUS_RCVD == wslay_event_get_status_code_sent(ctx));
  wslay_event_context_free(ctx);
}

void test_wslay_event_recv_close_without_code(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  const uint8_t msg[] = {0x88u, 0x00};
  struct scripted_data_feed df;
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg));
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.recv_callback = scripted_recv_callback;
  ud.df = &df;
  wslay_event_context_client_init(&ctx, &callbacks, &ud);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  CU_ASSERT(1 == wslay_event_get_close_received(ctx));
  CU_ASSERT(WSLAY_CODE_NO_STATUS_RCVD ==
            wslay_event_get_status_code_received(ctx));
  wslay_event_context_free(ctx);
}

void test_wslay_event_reply_close(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  /* Masked close frame with code = 1009, reason = "Hello" */
  const uint8_t msg[] = {
      0x88u, 0x87u, 0x00u, 0x00u, 0x00u, 0x00u, 0x03, 0xf1, /* 1009 */
      0x48,  0x65,  0x6c,  0x6c,  0x6f                      /* "Hello" */
  };
  const uint8_t ans[] = {
      0x88u, 0x07u, 0x03, 0xf1,      /* 1009 */
      0x48,  0x65,  0x6c, 0x6c, 0x6f /* "Hello" */
  };
  struct scripted_data_feed df;
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg));
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  callbacks.recv_callback = scripted_recv_callback;
  memset(&acc, 0, sizeof(acc));
  ud.df = &df;
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  CU_ASSERT(1 == wslay_event_get_queued_msg_count(ctx));
  /* 7 bytes = 2 bytes status code + "Hello" */
  CU_ASSERT(7 == wslay_event_get_queued_msg_length(ctx));
  CU_ASSERT(1 == wslay_event_get_close_received(ctx));
  CU_ASSERT(WSLAY_CODE_MESSAGE_TOO_BIG ==
            wslay_event_get_status_code_received(ctx));
  CU_ASSERT(WSLAY_CODE_ABNORMAL_CLOSURE ==
            wslay_event_get_status_code_sent(ctx));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT(0 == wslay_event_get_queued_msg_count(ctx));
  CU_ASSERT(0 == wslay_event_get_queued_msg_length(ctx));
  CU_ASSERT(9 == acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  CU_ASSERT(1 == wslay_event_get_close_sent(ctx));
  CU_ASSERT(WSLAY_CODE_MESSAGE_TOO_BIG ==
            wslay_event_get_status_code_received(ctx));
  CU_ASSERT(WSLAY_CODE_MESSAGE_TOO_BIG ==
            wslay_event_get_status_code_sent(ctx));
  wslay_event_context_free(ctx);
}

void test_wslay_event_no_more_msg(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  memset(&callbacks, 0, sizeof(callbacks));
  wslay_event_context_server_init(&ctx, &callbacks, NULL);
  CU_ASSERT(0 == wslay_event_queue_close(ctx, 0, NULL, 0));
  CU_ASSERT(WSLAY_ERR_NO_MORE_MSG == wslay_event_queue_close(ctx, 0, NULL, 0));
  wslay_event_context_free(ctx);
}

void test_wslay_event_callback_failure(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.recv_callback = fail_recv_callback;
  callbacks.send_callback = fail_send_callback;
  wslay_event_context_server_init(&ctx, &callbacks, NULL);
  CU_ASSERT(WSLAY_ERR_CALLBACK_FAILURE == wslay_event_recv(ctx));
  /* close control frame is in queue */
  CU_ASSERT(WSLAY_ERR_CALLBACK_FAILURE == wslay_event_send(ctx));
  wslay_event_context_free(ctx);
}

static void no_buffering_callback(wslay_event_context_ptr ctx,
                                  const struct wslay_event_on_msg_recv_arg *arg,
                                  void *user_data) {
  if (arg->opcode == WSLAY_PING) {
    CU_ASSERT(3 == arg->msg_length);
    CU_ASSERT(0 == memcmp("Foo", arg->msg, arg->msg_length));
  } else {
    CU_ASSERT(WSLAY_TEXT_FRAME == arg->opcode);
    CU_ASSERT(0 == arg->msg_length);
  }
}

void test_wslay_event_no_buffering(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  const uint8_t msg[] = {
      0x01, 0x03, 0x48, 0x65, 0x6c, /* "Hel" */
      0x89, 0x03, 0x46, 0x6f, 0x6f, /* ping with "Foo" */
      0x80, 0x02, 0x6c, 0x6f,       /* "lo" */
  };
  struct scripted_data_feed df;
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg));
  memset(&callbacks, 0, sizeof(callbacks));
  ud.df = &df;
  callbacks.recv_callback = scripted_recv_callback;
  callbacks.on_msg_recv_callback = no_buffering_callback;
  wslay_event_context_client_init(&ctx, &callbacks, &ud);
  wslay_event_config_set_no_buffering(ctx, 1);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  /* pong must be queued */
  CU_ASSERT(wslay_event_want_write(ctx));
  wslay_event_context_free(ctx);
}

static void
text_rsv1_on_msg_recv_callback(wslay_event_context_ptr ctx,
                               const struct wslay_event_on_msg_recv_arg *arg,
                               void *user_data) {
  CU_ASSERT(WSLAY_TEXT_FRAME == arg->opcode);
  CU_ASSERT(WSLAY_RSV1_BIT == arg->rsv);
}

void test_wslay_event_recv_text_frame_with_rsv1(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  const uint8_t msg[] = {
      0xc1, 0x07, 0xf2, 0x48, 0xcd, 0xc9, 0xc9, 0x07, 0x00 // "Hello" pm-deflate
  };
  const uint8_t fragmented[] = {
      0x41, 0x03, 0xf2, 0x48, 0xcd,      // First fragment
      0x80, 0x04, 0xc9, 0xc9, 0x07, 0x00 // Second fragment, RSV1 bit off
  };
  const uint8_t bad_fragment[] = {
      0x41, 0x03, 0xf2, 0x48, 0xcd, 0xc0,
      0x04, 0xc9, 0xc9, 0x07, 0x00 // RSV1 bit on
  };
  const uint8_t pingmsg[] = {
      0xc9, 0x03, 0x46, 0x6f, 0x6f /* ping with "Foo" */
  };
  struct scripted_data_feed df;

  /* Message marked with RSV1 should skip UTF-8 validation */
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg));
  memset(&callbacks, 0, sizeof(callbacks));
  ud.df = &df;
  callbacks.recv_callback = scripted_recv_callback;
  callbacks.on_msg_recv_callback = text_rsv1_on_msg_recv_callback;
  wslay_event_context_client_init(&ctx, &callbacks, &ud);
  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  CU_ASSERT(0 == wslay_event_want_write(ctx));
  wslay_event_context_free(ctx);

  /* UTF-8 validation is skipped for continuation frames if the
   * initial frame was marked with RSV1 bit */
  scripted_data_feed_init(&df, (const uint8_t *)fragmented, sizeof(fragmented));
  memset(&callbacks, 0, sizeof(callbacks));
  ud.df = &df;
  callbacks.recv_callback = scripted_recv_callback;
  callbacks.on_msg_recv_callback = text_rsv1_on_msg_recv_callback;
  wslay_event_context_client_init(&ctx, &callbacks, &ud);
  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  CU_ASSERT(0 == wslay_event_want_write(ctx));
  wslay_event_context_free(ctx);

  /* disallow RSV1 */
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg));
  wslay_event_context_client_init(&ctx, &callbacks, &ud);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  /* Close frame must be queued */
  CU_ASSERT(wslay_event_want_write(ctx));
  wslay_event_context_free(ctx);

  /* RSV1 is not allowed in continuation frame */
  scripted_data_feed_init(&df, (const uint8_t *)bad_fragment,
                          sizeof(bad_fragment));
  wslay_event_context_client_init(&ctx, &callbacks, &ud);
  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  /* Close frame must be queued */
  CU_ASSERT(wslay_event_want_write(ctx));
  wslay_event_context_free(ctx);

  /* RSV1 is not allowed in ping frame */
  scripted_data_feed_init(&df, (const uint8_t *)pingmsg, sizeof(pingmsg));
  wslay_event_context_client_init(&ctx, &callbacks, &ud);
  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  /* Close frame must be queued */
  CU_ASSERT(wslay_event_want_write(ctx));
  wslay_event_context_free(ctx);
}

void test_wslay_event_frame_too_big(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  /* Masked text frame */
  const uint8_t msg[] = {
      0x81, 0x85, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x65, 0x6c, 0x6c, 0x6f /* "Hello" */
  };
  const uint8_t ans[] = {
      0x88, 0x02, 0x03, 0xf1 /* 1009 */
  };
  struct scripted_data_feed df;
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg));
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  callbacks.recv_callback = scripted_recv_callback;
  memset(&acc, 0, sizeof(acc));
  ud.df = &df;
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);
  wslay_event_config_set_max_recv_msg_length(ctx, 4);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT(4 == acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  CU_ASSERT(1 == wslay_event_get_close_sent(ctx));
  CU_ASSERT(WSLAY_CODE_MESSAGE_TOO_BIG ==
            wslay_event_get_status_code_sent(ctx));
  wslay_event_context_free(ctx);
}

void test_wslay_event_message_too_big(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct my_user_data ud;
  struct accumulator acc;
  /* Masked text 2 frames */
  const uint8_t msg[] = {
      0x01, 0x85, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x65, 0x6c, 0x6c, 0x6f, /* "Hello" */
      0x80, 0x85, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x65, 0x6c, 0x6c, 0x6f /* "Hello" */
  };
  const uint8_t ans[] = {
      0x88, 0x02, 0x03, 0xf1 /* 1009 */
  };
  struct scripted_data_feed df;
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg));
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  callbacks.recv_callback = scripted_recv_callback;
  memset(&acc, 0, sizeof(acc));
  ud.df = &df;
  ud.acc = &acc;
  wslay_event_context_server_init(&ctx, &callbacks, &ud);
  wslay_event_config_set_max_recv_msg_length(ctx, 9);
  CU_ASSERT(0 == wslay_event_recv(ctx));
  CU_ASSERT(0 == wslay_event_send(ctx));
  CU_ASSERT(4 == acc.length);
  CU_ASSERT(0 == memcmp(ans, acc.buf, acc.length));
  CU_ASSERT(1 == wslay_event_get_close_sent(ctx));
  CU_ASSERT(WSLAY_CODE_MESSAGE_TOO_BIG ==
            wslay_event_get_status_code_sent(ctx));
  wslay_event_context_free(ctx);
}

void test_wslay_event_config_set_allowed_rsv_bits(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;

  memset(&callbacks, 0, sizeof(callbacks));

  CU_ASSERT(0 == wslay_event_context_server_init(&ctx, &callbacks, NULL));
  CU_ASSERT(WSLAY_RSV_NONE == ctx->allowed_rsv_bits);

  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);

  CU_ASSERT(WSLAY_RSV1_BIT == ctx->allowed_rsv_bits);

  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT | WSLAY_RSV2_BIT |
                                                   WSLAY_RSV3_BIT);

  CU_ASSERT(WSLAY_RSV1_BIT == ctx->allowed_rsv_bits);

  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV2_BIT | WSLAY_RSV3_BIT);

  CU_ASSERT(WSLAY_RSV_NONE == ctx->allowed_rsv_bits);

  wslay_event_context_free(ctx);
}

void test_wslay_event_write_fragmented_msg(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  const char msg[] = "Hello";
  struct scripted_data_feed df;
  struct wslay_event_fragmented_msg arg;
  const uint8_t ans[] = {0x01, 0x03, 0x48, 0x65, 0x6c, 0x80, 0x02, 0x6c, 0x6f};
  uint8_t buf[1024];
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg) - 1);
  df.feedseq[0] = 3;
  df.feedseq[1] = 2;
  memset(&callbacks, 0, sizeof(callbacks));
  wslay_event_context_server_init(&ctx, &callbacks, NULL);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.source.data = &df;
  arg.read_callback = scripted_read_callback;
  CU_ASSERT(0 == wslay_event_queue_fragmented_msg(ctx, &arg));
  CU_ASSERT(sizeof(ans) == wslay_event_write(ctx, buf, sizeof(buf)));
  CU_ASSERT(0 == memcmp(ans, buf, sizeof(ans)));
  wslay_event_context_free(ctx);
}

void test_wslay_event_write_fragmented_msg_empty_data(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct scripted_data_feed df;
  struct wslay_event_fragmented_msg arg;
  const uint8_t ans[] = {0x81, 0x00};
  uint8_t buf[1024];
  scripted_data_feed_init(&df, NULL, 0);
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  wslay_event_context_server_init(&ctx, &callbacks, NULL);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.source.data = &df;
  arg.read_callback = scripted_read_callback;
  CU_ASSERT(0 == wslay_event_queue_fragmented_msg(ctx, &arg));
  CU_ASSERT(sizeof(ans) == wslay_event_write(ctx, buf, sizeof(buf)));
  CU_ASSERT(0 == memcmp(ans, buf, sizeof(ans)));
  wslay_event_context_free(ctx);
}

void test_wslay_event_write_fragmented_msg_with_ctrl(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  const char msg[] = "Hello";
  struct scripted_data_feed df;
  struct wslay_event_fragmented_msg arg;
  struct wslay_event_msg ctrl_arg;
  const uint8_t ans[] = {
      0x01, 0x03, 0x48, 0x65, 0x6c, /* "Hel" */
      0x89, 0x00,                   /* unmasked ping */
      0x80, 0x02, 0x6c, 0x6f        /* "lo" */
  };
  uint8_t buf[1024];
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg) - 1);
  df.feedseq[0] = 3;
  df.feedseq[1] = 2;
  memset(&callbacks, 0, sizeof(callbacks));
  wslay_event_context_server_init(&ctx, &callbacks, NULL);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.source.data = &df;
  arg.read_callback = scripted_read_callback;
  CU_ASSERT(0 == wslay_event_queue_fragmented_msg(ctx, &arg));
  CU_ASSERT(1 == wslay_event_get_queued_msg_count(ctx));
  CU_ASSERT(0 == wslay_event_get_queued_msg_length(ctx));
  CU_ASSERT(4 == wslay_event_write(ctx, buf, 4));

  memset(&ctrl_arg, 0, sizeof(ctrl_arg));
  ctrl_arg.opcode = WSLAY_PING;
  ctrl_arg.msg_length = 0;
  CU_ASSERT(0 == wslay_event_queue_msg(ctx, &ctrl_arg));
  CU_ASSERT(2 == wslay_event_get_queued_msg_count(ctx));
  CU_ASSERT(7 == wslay_event_write(ctx, buf + 4, sizeof(buf) - 4));
  CU_ASSERT(0 == wslay_event_get_queued_msg_count(ctx));
  CU_ASSERT(0 == memcmp(ans, buf, sizeof(ans)));
  wslay_event_context_free(ctx);
}

void test_wslay_event_write_fragmented_msg_with_rsv1(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  const char msg[] = "Hello";
  struct scripted_data_feed df;
  struct wslay_event_fragmented_msg arg;
  const uint8_t ans[] = {0x41, 0x03, 0x48, 0x65, 0x6c, 0x80, 0x02, 0x6c, 0x6f};
  uint8_t buf[1024];
  scripted_data_feed_init(&df, (const uint8_t *)msg, sizeof(msg) - 1);
  df.feedseq[0] = 3;
  df.feedseq[1] = 2;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.send_callback = accumulator_send_callback;
  wslay_event_context_server_init(&ctx, &callbacks, NULL);
  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.source.data = &df;
  arg.read_callback = scripted_read_callback;
  CU_ASSERT(0 ==
            wslay_event_queue_fragmented_msg_ex(ctx, &arg, WSLAY_RSV1_BIT));
  CU_ASSERT(sizeof(ans) == wslay_event_write(ctx, buf, sizeof(buf)));
  CU_ASSERT(0 == memcmp(ans, buf, sizeof(ans)));
  wslay_event_context_free(ctx);
}

void test_wslay_event_write_msg_with_rsv1(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  const char msg[] = "Hello";
  struct wslay_event_msg arg;
  const uint8_t ans[] = {
      0xc1, 0x05, 0x48, 0x65, 0x6c, 0x6c, 0x6f /* "Hello" */
  };
  uint8_t buf[1024];
  memset(&callbacks, 0, sizeof(callbacks));
  wslay_event_context_server_init(&ctx, &callbacks, NULL);
  wslay_event_config_set_allowed_rsv_bits(ctx, WSLAY_RSV1_BIT);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.msg = (const uint8_t *)msg;
  arg.msg_length = 5;
  CU_ASSERT(0 == wslay_event_queue_msg_ex(ctx, &arg, WSLAY_RSV1_BIT));
  CU_ASSERT(sizeof(ans) == wslay_event_write(ctx, buf, sizeof(buf)));
  CU_ASSERT(0 == memcmp(ans, buf, sizeof(ans)));
  wslay_event_context_free(ctx);
}

void test_wslay_event_write_ctrl_msg_first(void) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  const char msg[] = "Hello";
  struct wslay_event_msg arg;
  const uint8_t ans[] = {
      0x89, 0x00,                              /* unmasked ping */
      0x81, 0x05, 0x48, 0x65, 0x6c, 0x6c, 0x6f /* "Hello" */
  };
  uint8_t buf[1024];
  memset(&callbacks, 0, sizeof(callbacks));
  wslay_event_context_server_init(&ctx, &callbacks, NULL);

  memset(&arg, 0, sizeof(arg));
  arg.opcode = WSLAY_PING;
  arg.msg_length = 0;
  CU_ASSERT(0 == wslay_event_queue_msg(ctx, &arg));
  arg.opcode = WSLAY_TEXT_FRAME;
  arg.msg = (const uint8_t *)msg;
  arg.msg_length = 5;
  CU_ASSERT(0 == wslay_event_queue_msg(ctx, &arg));
  CU_ASSERT(sizeof(ans) == wslay_event_write(ctx, buf, sizeof(buf)));
  CU_ASSERT(0 == memcmp(ans, buf, sizeof(ans)));
  wslay_event_context_free(ctx);
}

/*
 * Streaming test helpers.  Unlike the scripted_data_feed above, the
 * feed below is not limited to 8 KB and can hand the stream over in
 * arbitrary pieces, returning WSLAY_ERR_WOULDBLOCK when no piece is
 * currently available (as an edge-triggered event loop would see it).
 */
struct stream_feed {
  uint8_t *data;
  size_t length;
  size_t pos;   /* bytes already handed to the library */
  size_t ready; /* bytes readable so far */
  size_t piece; /* maximum bytes per callback invocation */
  size_t reads;
};

struct stream_capture;

struct stream_ud {
  struct stream_feed *df;
  struct stream_capture *acc;
};

static ssize_t stream_recv_callback(wslay_event_context_ptr ctx, uint8_t *data,
                                    size_t len, int flags, void *user_data) {
  struct stream_feed *sf = ((struct stream_ud *)user_data)->df;
  size_t n;
  (void)flags;
  ++sf->reads;
  if (sf->pos >= sf->ready) {
    wslay_event_set_error(ctx, WSLAY_ERR_WOULDBLOCK);
    return -1;
  }
  n = sf->ready - sf->pos;
  if (n > sf->piece) {
    n = sf->piece;
  }
  if (n > len) {
    n = len;
  }
  memcpy(data, sf->data + sf->pos, n);
  sf->pos += n;
  return (ssize_t)n;
}

struct stream_msg {
  uint8_t opcode;
  uint8_t *data;
  size_t length;
};

struct stream_capture {
  struct stream_msg msg[64];
  size_t count;
};

static void stream_on_msg_callback(wslay_event_context_ptr ctx,
                                   const struct wslay_event_on_msg_recv_arg *arg,
                                   void *user_data) {
  struct stream_capture *cap = ((struct stream_ud *)user_data)->acc;
  (void)ctx;
  CU_ASSERT(cap->count < 64);
  cap->msg[cap->count].opcode = arg->opcode;
  cap->msg[cap->count].length = arg->msg_length;
  if (arg->msg_length) {
    cap->msg[cap->count].data = malloc(arg->msg_length);
    memcpy(cap->msg[cap->count].data, arg->msg, arg->msg_length);
  } else {
    cap->msg[cap->count].data = NULL;
  }
  ++cap->count;
}

static size_t stream_put_frame(uint8_t *out, int fin, int opcode,
                               const uint8_t *payload, size_t length,
                               const uint8_t mask[4]) {
  uint8_t *p = out;
  size_t i;
  *p++ = (uint8_t)((fin ? 0x80 : 0x00) | opcode);
  if (length < 126) {
    *p++ = (uint8_t)(0x80 | length);
  } else if (length < (1u << 16)) {
    *p++ = 0x80 | 126;
    *p++ = (uint8_t)(length >> 8);
    *p++ = (uint8_t)(length & 0xff);
  } else {
    *p++ = 0x80 | 127;
    for (i = 0; i < 8; ++i) {
      *p++ = (uint8_t)((uint64_t)length >> (56 - 8 * i));
    }
  }
  memcpy(p, mask, 4);
  p += 4;
  for (i = 0; i < length; ++i) {
    p[i] = payload[i] ^ mask[i % 4];
  }
  return (size_t)(p - out) + length;
}

static void stream_capture_free(struct stream_capture *cap) {
  size_t i;
  for (i = 0; i < cap->count; ++i) {
    free(cap->msg[i].data);
  }
  cap->count = 0;
}

/*
 * Runs one receive scenario.  The library is fed the stream in pieces
 * of at most `piece' bytes, one piece per readable burst, until the
 * whole input has been consumed.  Returns the capture in *cap.
 */
static void stream_run(const uint8_t *stream, size_t stream_length,
                       size_t piece, int server,
                       struct stream_capture *cap) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct stream_ud ud;
  struct stream_feed sf;
  size_t off = 0;

  memset(cap, 0, sizeof(*cap));
  memset(&sf, 0, sizeof(sf));
  sf.data = (uint8_t *)stream;
  sf.length = stream_length;
  sf.piece = piece;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.recv_callback = stream_recv_callback;
  callbacks.on_msg_recv_callback = stream_on_msg_callback;
  ud.df = &sf;
  ud.acc = cap;
  if (server) {
    wslay_event_context_server_init(&ctx, &callbacks, &ud);
  } else {
    wslay_event_context_client_init(&ctx, &callbacks, &ud);
  }
  while (off < stream_length && wslay_event_want_read(ctx)) {
    size_t n = stream_length - off < piece ? stream_length - off : piece;
    off += n;
    sf.ready = off;
    if (wslay_event_recv(ctx) != 0) {
      CU_FAIL("wslay_event_recv returned an error");
      break;
    }
  }
  wslay_event_context_free(ctx);
}

/*
 * Like stream_run, but the whole input is readable from the first
 * wakeup and recv_callback hands it over `piece' bytes at a time.  A
 * single wslay_event_recv() call must drain all of it, because an
 * edge-triggered event loop gets no further notification for data that
 * is already sitting in the socket buffer.
 */
static void stream_run_single_wakeup(const uint8_t *stream,
                                     size_t stream_length, size_t piece,
                                     int server, struct stream_capture *cap) {
  wslay_event_context_ptr ctx;
  struct wslay_event_callbacks callbacks;
  struct stream_ud ud;
  struct stream_feed sf;

  memset(cap, 0, sizeof(*cap));
  memset(&sf, 0, sizeof(sf));
  sf.data = (uint8_t *)stream;
  sf.length = stream_length;
  sf.ready = stream_length;
  sf.piece = piece;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.recv_callback = stream_recv_callback;
  callbacks.on_msg_recv_callback = stream_on_msg_callback;
  ud.df = &sf;
  ud.acc = cap;
  if (server) {
    wslay_event_context_server_init(&ctx, &callbacks, &ud);
  } else {
    wslay_event_context_client_init(&ctx, &callbacks, &ud);
  }
  if (wslay_event_recv(ctx) != 0) {
    CU_FAIL("wslay_event_recv returned an error");
  }
  CU_ASSERT(stream_length == sf.pos);
  wslay_event_context_free(ctx);
}

/*
 * A long masked message must be decoded byte-exactly regardless of how
 * the transport splits it.  This exercises the vectorised unmasking
 * path, which used to rotate the mask key in the wrong direction and
 * corrupt every 8-byte word after the first chunk.
 */
void test_wslay_event_recv_masked_large_message(void) {
  const size_t payload_length = 40000;
  const uint8_t mask[4] = {0x37, 0xfa, 0x21, 0x3d};
  uint8_t *payload = malloc(payload_length);
  uint8_t *stream = malloc(payload_length + 14);
  size_t stream_length, i;
  size_t pieces[] = {1, 2, 3, 7, 15, 16, 17, 993, 4096, 30000};
  size_t p;

  for (i = 0; i < payload_length; ++i) {
    payload[i] = (uint8_t)(i * 31 + 7);
  }
  stream_length = stream_put_frame(stream, 1, WSLAY_BINARY_FRAME, payload,
                                   payload_length, mask);
  for (p = 0; p < sizeof(pieces) / sizeof(pieces[0]); ++p) {
    struct stream_capture cap;
    stream_run(stream, stream_length, pieces[p], 1, &cap);
    CU_ASSERT(1 == cap.count);
    if (1 == cap.count) {
      CU_ASSERT(WSLAY_BINARY_FRAME == cap.msg[0].opcode);
      CU_ASSERT(payload_length == cap.msg[0].length);
      CU_ASSERT(0 == memcmp(payload, cap.msg[0].data, payload_length));
    }
    stream_capture_free(&cap);
  }
  free(stream);
  free(payload);
}

/*
 * Control frames (ping, close) may be interleaved between the
 * fragments of a data message.  The application must observe the data
 * message exactly once, in order, followed by the control messages in
 * the order they were sent, and the close frame must be delivered.
 */
void test_wslay_event_recv_interleaved_ctrl_and_close(void) {
  const uint8_t mask[4] = {0x01, 0x02, 0x03, 0x04};
  const char *part1 = "Hello, ";
  const char *part2 = "fragmented ";
  const char *part3 = "world";
  const uint8_t close_payload[] = {0x03, 0xe8}; /* 1000 */
  uint8_t *stream = malloc(4096);
  size_t stream_length = 0;
  size_t i;

  stream_length += stream_put_frame(stream + stream_length, 0,
                                    WSLAY_TEXT_FRAME, (const uint8_t *)part1,
                                    strlen(part1), mask);
  stream_length += stream_put_frame(stream + stream_length, 1, WSLAY_PING,
                                    (const uint8_t *)"ping!", 5, mask);
  stream_length += stream_put_frame(stream + stream_length, 0,
                                    WSLAY_CONTINUATION_FRAME,
                                    (const uint8_t *)part2, strlen(part2),
                                    mask);
  stream_length += stream_put_frame(stream + stream_length, 1, WSLAY_PONG,
                                    (const uint8_t *)"pong", 4, mask);
  stream_length += stream_put_frame(stream + stream_length, 1,
                                    WSLAY_CONTINUATION_FRAME,
                                    (const uint8_t *)part3, strlen(part3),
                                    mask);
  stream_length += stream_put_frame(stream + stream_length, 1,
                                    WSLAY_CONNECTION_CLOSE, close_payload,
                                    sizeof(close_payload), mask);

  for (i = 1; i <= 17; i += 4) {
    struct stream_capture cap;
    stream_run(stream, stream_length, i, 1, &cap);
    CU_ASSERT(4 == cap.count);
    if (4 == cap.count) {
      /*
       * Control frames that are interleaved between fragments are
       * delivered as soon as they complete, so they precede the data
       * message, which is only delivered once its final fragment has
       * arrived.  The data message must still be assembled intact.
       */
      CU_ASSERT(WSLAY_PING == cap.msg[0].opcode);
      CU_ASSERT(5 == cap.msg[0].length);
      CU_ASSERT(0 == memcmp(cap.msg[0].data, "ping!", 5));
      CU_ASSERT(WSLAY_PONG == cap.msg[1].opcode);
      CU_ASSERT(4 == cap.msg[1].length);
      CU_ASSERT(0 == memcmp(cap.msg[1].data, "pong", 4));
      CU_ASSERT(WSLAY_TEXT_FRAME == cap.msg[2].opcode);
      CU_ASSERT(strlen(part1) + strlen(part2) + strlen(part3) ==
                cap.msg[2].length);
      CU_ASSERT(0 == memcmp(cap.msg[2].data, "Hello, fragmented world",
                            cap.msg[2].length));
      CU_ASSERT(WSLAY_CONNECTION_CLOSE == cap.msg[3].opcode);
      CU_ASSERT(2 == cap.msg[3].length);
    }
    stream_capture_free(&cap);
  }
  free(stream);
}

/*
 * Imitates an edge-triggered event loop: data becomes readable in
 * bursts and the library is expected to drain everything that is
 * available.  Previously a header split across the end of a burst
 * stalled the whole connection until the peer sent more data.
 */
void test_wslay_event_recv_edge_triggered(void) {
  const uint8_t mask[4] = {0x11, 0x22, 0x33, 0x44};
  uint8_t payload[600];
  uint8_t *stream = malloc(4096);
  size_t stream_length = 0;
  size_t i;
  size_t bursts[] = {1, 2, 3, 5, 13, 64, 600};
  size_t b;

  for (i = 0; i < sizeof(payload); ++i) {
    payload[i] = (uint8_t)i;
  }
  stream_length += stream_put_frame(stream + stream_length, 1,
                                    WSLAY_BINARY_FRAME, payload,
                                    sizeof(payload), mask);
  for (b = 0; b < sizeof(bursts) / sizeof(bursts[0]); ++b) {
    struct stream_capture cap;
    stream_run(stream, stream_length, bursts[b], 1, &cap);
    CU_ASSERT(1 == cap.count);
    if (1 == cap.count) {
      CU_ASSERT(sizeof(payload) == cap.msg[0].length);
      CU_ASSERT(0 == memcmp(payload, cap.msg[0].data, sizeof(payload)));
    }
    stream_capture_free(&cap);
  }

  /* Everything readable at once, but the callback yields it gradually. */
  for (i = 1; i <= 700; i += 99) {
    struct stream_capture cap;
    stream_run_single_wakeup(stream, stream_length, i, 1, &cap);
    CU_ASSERT(1 == cap.count);
    if (1 == cap.count) {
      CU_ASSERT(sizeof(payload) == cap.msg[0].length);
      CU_ASSERT(0 == memcmp(payload, cap.msg[0].data, sizeof(payload)));
    }
    stream_capture_free(&cap);
  }
  free(stream);
}
