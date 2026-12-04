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
 * A fatal failure, after which the VM can't say what was stored, restarts the device (psa_panic): the call never
 * returns, and the normal world starts again too.
 */
#define CARDLANG_TFM_PING 0 /* answers with CARDLANG_TFM_HELLO followed by the request's bytes */
#define CARDLANG_TFM_INSTALL                                                                                           \
	2                            /* applet: a new, zeroed partition, then on_install (BP-55). An applet that is    \
				      * installed stays as it is, and the call fails with PSA_ERROR_ALREADY_EXISTS */
#define CARDLANG_TFM_SESSION_START 3 /* applet */
#define CARDLANG_TFM_SESSION_END   4 /* applet; no response */
#define CARDLANG_TFM_RESET         5 /* no request: a security reset, which ends every applet's session; no response */
#define CARDLANG_TFM_COMMAND       6 /* applet, the response capacity (2 bytes, little-endian), the request */
#define CARDLANG_TFM_SELECT        7 /* applet (ISO 7816): on_select, after starting a session if deselected */
#define CARDLANG_TFM_DESELECT      8 /* applet: ends the session, and the next SELECT starts one (BP-56) */
#define CARDLANG_TFM_APPLETS                                                                                           \
	9 /* answers, for each applet: binding (1), or 0 if it isn't available; its state (1,                          \
	   * below); SHA-256 of its image (32); name length (1), name */
#define CARDLANG_TFM_NOT_INSTALLED 0u
#define CARDLANG_TFM_INSTALLED     1u
#define CARDLANG_TFM_OTHER_DATA                                                                                        \
	2u                         /* unavailable: what is installed is another applet, or a version of this one that  \
				    * stores other data (IMG-14). It stays as it is */
#define CARDLANG_TFM_NOT_LOADED 3u /* unavailable: the storage, the arena or the VM can't take it */
/* In a test build alone (CARDLANG_TFM_TEST). */
#define CARDLANG_TFM_HAL_CHECK  1  /* runs vm/c/test/hal_check.c on new storage, then starts the applets again */
#define CARDLANG_TFM_SEED       10 /* applet, the seed */
#define CARDLANG_TFM_INTERRUPT  11 /* applet, n (4 bytes, little-endian): the n-th commit from now is cut */
#define CARDLANG_TFM_BUDGET     12 /* applet: answers the instructions its last entry used (4 bytes, little-endian) */
#define CARDLANG_TFM_LOAD       13 /* an offset (4 bytes, little-endian), bytes: a part of an image, kept in RAM */
#define CARDLANG_TFM_START                                                                                             \
	14 /* the image's size (4 bytes, little-endian), and optionally a byte 1 to keep the                           \
	    * storage, which is erased otherwise: makes the loaded image applet 0, in place of                         \
	    * those built in, as at a start of the device; answers its cl_load_status (1), or                          \
	    * CARDLANG_TFM_NO_ROOM if the storage or the arena is too small */
#define CARDLANG_TFM_NO_ROOM 0xFFu
#define CARDLANG_TFM_STACK                                                                                             \
	15 /* answers the partition's stack size, and the most it has used since the start (4                          \
	    * bytes each, little-endian) */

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
