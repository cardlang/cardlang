/*
 * cardlang_tfm.h - the CARDLANG partition's service, and the frames the non-secure bridge carries over its UART.
 *
 * Shared by the partition (secure) and the bridge (non-secure).
 */
#ifndef CARDLANG_TFM_H
#define CARDLANG_TFM_H

/* The service's calls: the type of a psa_call. in_vec[0] is the request, out_vec[0] the response. */
#define CARDLANG_TFM_PING 0           /* answers with CARDLANG_TFM_HELLO followed by the request's bytes */
#define CARDLANG_TFM_HAL_CHECK 1      /* formats the storage, runs vm/c/test/hal_check.c, answers with its report */

/*
 * The CARDLANG_FLASH service, which only the CARDLANG partition may call: its flash region, by offset within it.
 * Numbers are little-endian 32-bit words.
 *   INFO     out: sector size, sector count, program unit
 *   READ     in[0]: offset, length;  out: the bytes
 *   PROGRAM  in[0]: offset;  in[1]: the bytes
 *   ERASE    in[0]: the sector
 */
#define CARDLANG_FLASH_INFO 0
#define CARDLANG_FLASH_READ 1
#define CARDLANG_FLASH_PROGRAM 2
#define CARDLANG_FLASH_ERASE 3

#define CARDLANG_TFM_HELLO "CardLang partition: "

/* The largest request or response, the profile's 1280 bytes (BP-48). */
#define CARDLANG_TFM_MAX_MSG 1280u

/*
 * The bridge's frames. Two magic bytes open each frame, so that the host can skip any log text on the same UART.
 * Lengths and the status are big-endian.
 *
 *   request,  host to bridge:  C1 1A | type (1) | length (2) | request
 *   response, bridge to host:  C1 1A | status (4, a psa_status_t) | length (2) | response
 *
 * At start, the bridge sends one response frame with status 0 and the payload "ready", before it reads requests.
 */
#define CARDLANG_BRIDGE_MAGIC0 0xC1u
#define CARDLANG_BRIDGE_MAGIC1 0x1Au
#define CARDLANG_BRIDGE_READY "ready"

#endif
