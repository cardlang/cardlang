/*
 * cardlang_tfm.h - the CARDLANG partition's service, and the frames the non-secure bridge carries over its UART.
 *
 * Shared by the partition (secure) and the bridge (non-secure).
 */
#ifndef CARDLANG_TFM_H
#define CARDLANG_TFM_H

/*
 * The service's calls: the type of a psa_call. in_vec[0] is the request; out_vec[0] the response, and out_vec[1], if
 * the caller gives one, the VM's result (CARDLANG_TFM_RESULT bytes).
 *
 * The calls to an applet start their request with the applet's number in the applet table (CARDLANG_TFM_APPLETS).
 * Their response is the binding's: for the raw binding, the envelope of BP-53 (category, a 2-byte code, the data);
 * for ISO 7816, the data and the status word (BP-51). A call in the wrong lifecycle
 * state, such as a command without a session, has an empty one.
 *
 * The build can leave an applet's session to the secure side (CARDLANG_TFM_BOOT_SESSIONS). The partition then installs
 * the applet, and starts its session, before it serves any call. INSTALL, SESSION_START, SESSION_END and DESELECT of
 * that applet fail with PSA_ERROR_NOT_PERMITTED, and RESET leaves its session as it is.
 *
 * A fatal failure, after which the VM can't say what was stored, restarts the device (psa_panic): the call never
 * returns, and the normal world starts again too.
 */
/* Answers with CARDLANG_TFM_HELLO followed by the request's bytes. */
#define CARDLANG_TFM_PING          0
/*
 * Applet: a new, zeroed partition, then on_install (BP-55). An applet that is installed stays as it is, and the call
 * fails with PSA_ERROR_ALREADY_EXISTS.
 */
#define CARDLANG_TFM_INSTALL       2
/* Applet. */
#define CARDLANG_TFM_SESSION_START 3
/* Applet; no response. */
#define CARDLANG_TFM_SESSION_END   4
/* No request: a security reset, which ends every applet's session, but for those the secure side runs; no response. */
#define CARDLANG_TFM_RESET         5
/* Applet, the response capacity (2 bytes, little-endian), the request. */
#define CARDLANG_TFM_COMMAND       6
/* Applet (ISO 7816): on_select, after starting a session if deselected. */
#define CARDLANG_TFM_SELECT        7
/* Applet: ends the session, and the next SELECT starts one (BP-56). */
#define CARDLANG_TFM_DESELECT      8
/*
 * Answers, for each applet: binding (1), or 0 if it isn't available; its state (1, below); SHA-256 of its image (32);
 * name length (1), name.
 */
#define CARDLANG_TFM_APPLETS       9
#define CARDLANG_TFM_NOT_INSTALLED 0u
#define CARDLANG_TFM_INSTALLED     1u
/*
 * Unavailable: what is installed is another applet, or a version of this one that stores other data (IMG-14). It stays
 * as it is.
 */
#define CARDLANG_TFM_OTHER_DATA    2u
/* Unavailable: the storage, the arena or the VM can't take it. */
#define CARDLANG_TFM_NOT_LOADED    3u

/* In a test build alone (CARDLANG_TFM_TEST). */
/* Runs vm/c/test/hal_check.c on new storage, then starts the applets again. */
#define CARDLANG_TFM_HAL_CHECK 1
/* Applet, the seed. */
#define CARDLANG_TFM_SEED      10
/* Applet, n (4 bytes, little-endian): the n-th commit from now is cut. */
#define CARDLANG_TFM_INTERRUPT 11
/* Applet: answers the instructions its last entry used (4 bytes, little-endian). */
#define CARDLANG_TFM_BUDGET    12
/* An offset (4 bytes, little-endian), bytes: a part of an image, kept in RAM. */
#define CARDLANG_TFM_LOAD      13
/*
 * The image's size (4 bytes, little-endian), and optionally a byte 1 to keep the storage, which is erased otherwise:
 * makes the loaded image applet 0, in place of those built in, as at a start of the device; answers its cl_load_status
 * (1), or CARDLANG_TFM_NO_ROOM if the storage or the arena is too small.
 */
#define CARDLANG_TFM_START     14
#define CARDLANG_TFM_NO_ROOM   0xFFu
/* Answers the partition's stack size, and the most it has used since the start (4 bytes each, little-endian). */
#define CARDLANG_TFM_STACK     15

/*
 * In a demo build alone (CARDLANG_TFM_DEMO), for a program that shows how the storage journal works
 * (ports/journal/README.md). In these two calls, every number is a 32-bit little-endian word.
 */
/*
 * What is in the journal's region, but never the data. Without a request, it answers the region: its first
 * CARDLANG_TFM_REGION_WORDS words, then the words of each base sector and those of each log sector. With a request of
 * two words, a log sector's place in the log area and a number n, it answers as many of that sector's records as fit,
 * from the n-th on, which is 0 for the first. The sector's log is over where the answer has room for more.
 */
#define CARDLANG_TFM_JOURNAL 16
/* A word n: the power is cut in the middle of the n-th commit from now, which leaves half of its record in the flash.
 * The device then restarts, and the call that commits never returns. */
#define CARDLANG_TFM_CUT     17

/* The region's words. The kind of memory is as cl_journal.h numbers it: 0 is flash, 1 is overwrite memory. */
enum {
	CARDLANG_TFM_REGION_MEMORY_KIND = 0,
	CARDLANG_TFM_REGION_SECTOR_SIZE,
	CARDLANG_TFM_REGION_PROGRAM_UNIT,
	CARDLANG_TFM_REGION_BASE_SECTORS,
	CARDLANG_TFM_REGION_LOG_SECTORS,
	/* The sequence number of the next commit. */
	CARDLANG_TFM_REGION_NEXT_TAG,
	CARDLANG_TFM_REGION_WORDS
};
/* A base sector's words. A spare has only zeros. */
enum {
	CARDLANG_TFM_BASE_HAS_PAGE = 0,
	CARDLANG_TFM_BASE_PAGE,
	CARDLANG_TFM_BASE_VERSION,
	/* The highest sequence number of a commit that the page contains. */
	CARDLANG_TFM_BASE_APPLIED,
	CARDLANG_TFM_BASE_WORDS
};
/* A log sector's words: a state (0 is free, 1 is in use, 2 is the one records are appended to), and its number. */
enum {
	CARDLANG_TFM_LOG_STATE = 0,
	CARDLANG_TFM_LOG_NUMBER,
	CARDLANG_TFM_LOG_WORDS
};
/* A record's words, which are the fields of cl_journal_view_record in ports/journal/journal_view.h. */
enum {
	CARDLANG_TFM_RECORD_TYPE = 0,
	CARDLANG_TFM_RECORD_POSITION,
	CARDLANG_TFM_RECORD_SIZE,
	CARDLANG_TFM_RECORD_TAG,
	CARDLANG_TFM_RECORD_PARTITION,
	CARDLANG_TFM_RECORD_OFFSET,
	CARDLANG_TFM_RECORD_LENGTH,
	CARDLANG_TFM_RECORD_NUMBER,
	CARDLANG_TFM_RECORD_WORDS
};

/* The VM's result in out_vec[1]: kind (a cl_result_kind), category, code (2 bytes, little-endian). */
#define CARDLANG_TFM_RESULT 4u

/*
 * The CARDLANG_FLASH service, which only the CARDLANG partition may call: its flash region, by offset within it.
 * Numbers are little-endian 32-bit words.
 *   INFO     out: sector size, sector count, program unit
 *   READ     in[0]: offset, length;  out: the bytes
 *   PROGRAM  in[0]: offset;  in[1]: the bytes
 *   ERASE    in[0]: the sector
 */
#define CARDLANG_FLASH_INFO    0
#define CARDLANG_FLASH_READ    1
#define CARDLANG_FLASH_PROGRAM 2
#define CARDLANG_FLASH_ERASE   3

#define CARDLANG_TFM_HELLO "CardLang partition: "

/* The largest message, and the most a call's request or response adds to it. The profile asks for at least 1280 bytes
 * (BP-48); PIV's certificates need more. */
#define CARDLANG_TFM_MAX_MSG  3072u
#define CARDLANG_TFM_HEADROOM 8u

/*
 * The bridge's frames. Two magic bytes open each frame, so that the host can skip any log text on the same UART.
 * Lengths and the status are big-endian.
 *
 *   request,  host to bridge:  C1 1A | type (1) | length (2) | request
 *   response, bridge to host:  C1 1A | status (4, a psa_status_t) | length (2) | result length (1) | response | result
 *
 * The result is out_vec[1]. At start, the bridge sends one response frame with status 0 and the response "ready",
 * before it reads requests.
 */
#define CARDLANG_BRIDGE_MAGIC0 0xC1u
#define CARDLANG_BRIDGE_MAGIC1 0x1Au
#define CARDLANG_BRIDGE_READY  "ready"

#endif
