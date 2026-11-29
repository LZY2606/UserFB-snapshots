/**
 * @file re_jbuf.h  Interface to Jitter Buffer
 *
 * Copyright (C) 2010 Creytiv.com
 */
struct jbuf;
struct rtp_header;
struct mbuf;

/** Jitter buffer statistics */
struct jbuf_stat {
	uint32_t n_put;        /**< Number of frames put into jitter buffer */
	uint32_t n_get;        /**< Number of frames got from jitter buffer */
	uint32_t n_oos;        /**< Number of out-of-sequence frames        */
	uint32_t n_dups;       /**< Number of duplicate frames detected     */
	uint32_t n_late;       /**< Number of frames arriving too late      */
	uint32_t n_lost;       /**< Number of lost frames                   */
	uint32_t n_overflow;   /**< Number of overflows                     */
	uint32_t n_underflow;  /**< Number of underflows                    */
	uint32_t n_flush;      /**< Number of times jitter buffer flushed   */
};


int  jbuf_alloc(struct jbuf **jbp, uint32_t min, uint32_t max);
int  jbuf_put(struct jbuf *jb, const struct rtp_header *hdr, void *mem);
int  jbuf_get(struct jbuf *jb, struct rtp_header *hdr, void **mem);
void jbuf_flush(struct jbuf *jb);
int  jbuf_stats(const struct jbuf *jb, struct jbuf_stat *jstat);
int  jbuf_debug(struct re_printf *pf, const struct jbuf *jb);


/**
 * Configuration of an RFC 2198 RED aware jitter buffer
 *
 * The jitter buffer handles a single SSRC at a fixed sample rate and a fixed
 * packet time. Each slot covers one packet time.
 */
struct jbuf_red_conf {
	uint32_t ssrc;          /**< Expected synchronization source        */
	uint8_t  audio_pt;      /**< Payload type of the plain audio blocks  */
	uint8_t  red_pt;        /**< Payload type of RED packets             */
	uint32_t rate;          /**< Media clock rate in [Hz], must be > 0   */
	uint32_t ptime_ticks;   /**< Timestamp ticks per packet, must be > 0 */
	uint64_t delay_us;      /**< Playout delay added to the anchor time  */
	uint16_t history_depth; /**< Max accepted redundant generations      */
	uint16_t window;        /**< Slot window; positive and below 32768    */
};

/** One playout frame returned by jbuf_get_red() */
struct jbuf_frame {
	struct rtp_header hdr;  /**< RTP header of the played slot           */
	struct mbuf *mb;        /**< Independent payload mbuf (audio_pt)     */
	bool redundant;         /**< True if restored from a RED block       */
};

int  jbuf_alloc_red(struct jbuf **jbp, const struct jbuf_red_conf *conf);
int  jbuf_put_red(struct jbuf *jb, const struct rtp_header *hdr,
		  struct mbuf *mb, uint64_t now_us);
int  jbuf_get_red(struct jbuf *jb, uint64_t now_us,
		  struct jbuf_frame *frame);
