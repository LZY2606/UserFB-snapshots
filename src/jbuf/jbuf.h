/**
 * @file jbuf.h  Internal jitter buffer definitions
 *
 * Copyright (C) 2010 Creytiv.com
 */

#ifndef JBUF_H__
#define JBUF_H__

#include <re_types.h>
#include <re_fmt.h>
#include <re_list.h>
#include <re_mbuf.h>
#include <re_mem.h>
#include <re_rtp.h>
#include <re_jbuf.h>


#ifndef RELEASE
#define JBUF_STAT 1  /**< Jitter buffer statistics */
#endif


/** One buffered playout slot */
struct jbuf_slot {
	struct mbuf *mb;       /**< Reference counted payload (audio PT)  */
	struct rtp_header hdr; /**< Synthesized RTP header for this slot   */
	bool primary;          /**< True if filled by a primary packet     */
	bool used;             /**< Slot currently holds a frame           */
};


/**
 * Defines a jitter buffer
 *
 * The legacy mode keeps frames sorted in a linked list, the RED mode
 * maintains fixed-step timeline slots in a ring of conf.window entries.
 */
struct jbuf {
	struct list pooll;   /**< List of free frames in pool               */
	struct list framel;  /**< List of buffered frames                   */
	uint32_t n;          /**< [# frames] Current # of frames in buffer  */
	uint32_t min;        /**< [# frames] Minimum # of frames to buffer  */
	uint32_t max;        /**< [# frames] Maximum # of frames to buffer  */
	uint16_t seq_put;    /**< Sequence number for last jbuf_put()       */
	bool running;        /**< Jitter buffer is running                  */

#if JBUF_STAT
	uint16_t seq_get;      /**< Timestamp of last played frame */
	struct jbuf_stat stat; /**< Jitter buffer Statistics       */
#endif

	bool red;                  /**< True for a RED aware instance    */
	struct jbuf_red_conf conf; /**< RED configuration                */
	bool anchored;             /**< Timeline anchor established      */
	uint16_t anchor_seq;       /**< Anchor sequence number S         */
	uint32_t anchor_ts;        /**< Anchor RTP timestamp T           */
	uint64_t anchor_arrival;   /**< Anchor arrival time A [us]       */
	uint32_t play_k;           /**< Slots advanced since the anchor    */
	uint16_t front;            /**< Highest primary seq accepted     */
	bool front_valid;          /**< The front value is valid         */
	uint32_t nused;            /**< Number of occupied slots         */
	struct jbuf_slot *slot;    /**< Ring of conf.window slots        */
};


void jbuf_destructor(void *data);
void jbuf_red_flush(struct jbuf *jb);


#endif /* JBUF_H__ */
