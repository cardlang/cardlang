/*
 * cardlang_partition.c - the CARDLANG secure partition: the C VM, one context for each applet built into the firmware
 * (applets.h), on the HAL of TF-M, behind one service (cardlang_tfm.h).
 *
 * At start it opens the storage journal, with one data partition, one key map and one install record for each applet,
 * loads each applet's image, and resumes those that are installed. It also installs the applets marked with
 * session_at_boot, and starts their sessions, which the normal world can't end or start again. Each applet has its own
 * VM context, HAL context, SESSION and STACK areas and operation contexts, taken from one arena, which is as large as
 * the applets built in need (cardlang_applet_sizes.h). They share the partition's C stack and the HAL's memory for
 * inputs and results, since one applet runs at a time.
 */
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "psa/service.h"
#include "psa_manifest/cardlang_partition.h"
#include "applets.h"
#include "cardlang_applet_sizes.h"
#include "cardlang_tfm.h"
#include "cl_vm.h"
#include "hal_tfm.h"
#ifdef CL_TFM_TEST_HOOKS
#include "hal_check.h"
#endif
#ifdef CL_TFM_DEMO
#include "journal_calls.h"
#endif

#ifndef CARDLANG_TFM_INSTRUCTIONS
/* Instructions per entry (VEX-42). */
#define CARDLANG_TFM_INSTRUCTIONS 1000000u
#endif
/* The response capacity of on_select. */
#define SELECT_CAPACITY 256u
/* The largest image a test build loads into RAM. */
#define LOAD_MAX        32768u
/* The arena hands out whole multiples of this, aligned to it. applets.cmake rounds each area to it too. */
#define ARENA_ALIGN     8u
#define IMAGE_ALIGN     4u
#define SHA256_SIZE     32u

/* The operation contexts of an applet. */
#define OPERATIONS_SIZE (CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE)
/* The arena that the applets built in need: their SESSION and STACK areas, and the operation contexts of each. */
#define APPLETS_ARENA   (CARDLANG_APPLET_AREAS + CARDLANG_APPLET_SLOTS * OPERATIONS_SIZE)
#ifdef CL_TFM_TEST_HOOKS
/* The least arena of a test build: a program it loads can need more than the applets built in. */
#define LOAD_ARENA 4096u
#define ARENA_SIZE (APPLETS_ARENA > LOAD_ARENA ? APPLETS_ARENA : LOAD_ARENA)
#else
#define ARENA_SIZE APPLETS_ARENA
#endif

/* Fields of an image's header (vm/image-format.md). */
#define IMAGE_BINDING         7u
#define IMAGE_PERSISTENT_SIZE 12u
#define IMAGE_SESSION_SIZE    16u
#define IMAGE_STACK_NEED      20u

/* The bindings (IMG-4), and the categories of an Err (BC-2). */
enum {
	BINDING_ISO7816 = 1,
	BINDING_RAW = 2
};
enum {
	CATEGORY_APPLICATION = 1
};

/* The places of a 32-bit number's bytes, from the lowest. The byte at place i is shifted by i bytes. */
enum {
	SECOND = 1,
	THIRD = 2,
	FOURTH = 3
};

/* An applet built into the firmware, with its contexts. */
typedef struct {
	cl_vm vm;
	cl_hal hal;
	bool loaded;
	/* What is installed is another applet, or a version that stores other data (IMG-14). */
	bool other_data;
	/* Its session ended with a deselection, and the next SELECT starts one (BP-56). */
	bool deselected;
	/* The image's cl_load_status, or CARDLANG_TFM_NO_ROOM. */
	uint8_t status;
	/* A binding, as in the image (IMG-4). */
	uint8_t binding;
} applet_slot;

_Static_assert(OPERATIONS_SIZE % ARENA_ALIGN == 0, "The arena hands out whole multiples of ARENA_ALIGN");
_Static_assert(CARDLANG_APPLET_SLOTS <= CL_TFM_APPS, "The firmware has more applets than the store holds");

static cl_tfm_store store;
static applet_slot slots[CARDLANG_APPLET_SLOTS];
static uint32_t slot_count;
/* The applets built in, or the one loaded. */
static const cardlang_applet *table = CARDLANG_APPLETS;
#ifdef CL_TFM_TEST_HOOKS
static _Alignas(IMAGE_ALIGN) uint8_t load_image[LOAD_MAX];
static cardlang_applet load_entry = {"loaded", load_image, 0, {0}, false};
#endif
static _Alignas(ARENA_ALIGN) uint8_t arena[ARENA_SIZE];
static uint32_t arena_used;
static uint8_t request[CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM];
static uint8_t response[CARDLANG_TFM_MAX_MSG + CARDLANG_TFM_HEADROOM];

static uint32_t get_le32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | ((uint32_t)bytes[SECOND] << (SECOND * CHAR_BIT)) |
	       ((uint32_t)bytes[THIRD] << (THIRD * CHAR_BIT)) | ((uint32_t)bytes[FOURTH] << (FOURTH * CHAR_BIT));
}

/* size zeroed bytes of the arena, or NULL. */
static uint8_t *take(uint32_t size)
{
	uint8_t *area;
	size = (size + ARENA_ALIGN - 1u) & ~(ARENA_ALIGN - 1u);
	if (size == 0) {
		size = ARENA_ALIGN;
	}
	if (size > ARENA_SIZE - arena_used) {
		return NULL;
	}
	area = arena + arena_used;
	arena_used += size;
	memset(area, 0, size);
	return area;
}

/* What an install record says is installed: SHA-256 of the applet's name and its storage fingerprint (IMG-14). The
 * fingerprint alone would let one applet take over the data of another of the same shape. */
static bool identity_of(uint32_t index, uint8_t identity[CL_TFM_IDENTITY])
{
	psa_hash_operation_t operation = PSA_HASH_OPERATION_INIT;
	size_t length = 0;
	bool hashed =
		psa_hash_setup(&operation, PSA_ALG_SHA_256) == PSA_SUCCESS &&
		psa_hash_update(&operation, (const uint8_t *)table[index].name, strlen(table[index].name)) ==
			PSA_SUCCESS &&
		psa_hash_update(&operation, table[index].image + CL_IMAGE_FINGERPRINT, SHA256_SIZE) == PSA_SUCCESS &&
		psa_hash_finish(&operation, identity, CL_TFM_IDENTITY, &length) == PSA_SUCCESS;
	/* The operation ends either way. */
	(void)psa_hash_abort(&operation);
	return hashed && length == CL_TFM_IDENTITY;
}

/* Resume a loaded applet if it's the one installed (VEX-43). If another is, or if the record can't be read, the
 * applet isn't available, and its storage stays as it is. */
static void resume(uint32_t index)
{
	applet_slot *slot = &slots[index];
	uint8_t stored[CL_TFM_IDENTITY];
	uint8_t mine[CL_TFM_IDENTITY];
	bool installed = false;

	if (cl_tfm_install_read(&slot->hal, &installed, stored) != CL_OK || !identity_of(index, mine)) {
		slot->loaded = false;
	} else if (installed && memcmp(stored, mine, sizeof mine) != 0) {
		slot->loaded = false;
		slot->other_data = true;
	} else if (installed) {
		(void)cl_vm_resume(&slot->vm);
	}
}

/*
 * Install an applet that isn't installed. The install record comes last, so a power cut before it leaves the applet not
 * installed, whatever else was stored, and the next install starts over. If the storage doesn't fail, result is
 * on_install's, and the applet is installed only if that is OK.
 */
static cl_status install_slot(applet_slot *slot, const uint8_t identity[CL_TFM_IDENTITY], cl_result *result)
{
	cl_status status = cl_tfm_hal_clear(&slot->hal);
	cl_status cleared;

	if (status != CL_OK) {
		return status;
	}
	*result = cl_vm_install(&slot->vm);
	if (result->kind == CL_RESULT_NONE) {
		return CL_FATAL;
	}
	if (result->kind == CL_RESULT_OK) {
		status = cl_tfm_install_write(&slot->hal, identity);
		if (status == CL_OK) {
			return CL_OK;
		}
		slot->vm.state = CL_STATE_NOT_INSTALLED;
	}
	if (status == CL_FATAL) {
		return CL_FATAL;
	}
	/* A failed install leaves nothing (BP-55). */
	cleared = cl_tfm_hal_clear(&slot->hal);
	return cleared == CL_FATAL ? CL_FATAL : status;
}

/* At a start, for an applet with session_at_boot: installs it if it isn't installed, and starts its session. Whether
 * the applet can be used. */
static bool start_boot_session(uint32_t index)
{
	applet_slot *slot = &slots[index];
	uint8_t identity[CL_TFM_IDENTITY];
	cl_result result;

	if (slot->vm.state == CL_STATE_NOT_INSTALLED &&
	    (!identity_of(index, identity) || install_slot(slot, identity, &result) != CL_OK ||
	     result.kind != CL_RESULT_OK)) {
		return false;
	}
	/* If on_session_start fails, the VM refuses the applet's commands, until the next start of the device. */
	return cl_vm_session_start(&slot->vm).kind != CL_RESULT_NONE;
}

/* The sessions that start with the device. As in the rest of the start, a failure makes applets unavailable, and
 * doesn't restart the device: it would restart over and over. */
static void start_boot_sessions(void)
{
	for (uint32_t index = 0; index < slot_count; index++) {
		if (table[index].session_at_boot && slots[index].loaded) {
			slots[index].loaded = start_boot_session(index);
			cl_tfm_store_wipe(&store);
		}
	}
	for (uint32_t index = 0; store.is_down && index < slot_count; index++) {
		slots[index].loaded = false;
	}
}

/* Load an applet into its slot, with its areas from the arena, and resume it if it's installed. */
static void load_slot(uint32_t index)
{
	const cardlang_applet *entry = &table[index];
	applet_slot *slot = &slots[index];
	if (entry->size < CL_IMAGE_HEADER || cl_tfm_hal_init(&slot->hal, &store, index) != CL_OK) {
		return;
	}
	uint32_t session_size = get_le32(entry->image + IMAGE_SESSION_SIZE);
	uint32_t stack_size = get_le32(entry->image + IMAGE_STACK_NEED);
	uint8_t *session = take(session_size);
	uint8_t *stack = take(stack_size);
	uint8_t *operations = take(OPERATIONS_SIZE);
	if (session == NULL || stack == NULL || operations == NULL) {
		return;
	}
	slot->binding = entry->image[IMAGE_BINDING];
	cl_config config = {session,
			    session_size,
			    stack,
			    stack_size,
			    CARDLANG_TFM_INSTRUCTIONS,
			    slot->binding,
#ifdef CL_TFM_TEST_HOOKS
			    true,
#else
			    false,
#endif
			    operations,
			    CL_OP_SLOTS * CL_HAL_OP_CTX_SIZE};
	slot->status = (uint8_t)cl_vm_load(&slot->vm, &config, entry->image, entry->size, &slot->hal);
	slot->loaded = slot->status == CL_LOAD_OK;
	if (slot->loaded) {
		resume(index);
	}
}

/* Open the storage and load every applet. The journal formats a region that holds no journal yet (JNL-6). Storage it
 * can't use, such as another layout's, stays as it is, and no applet starts (JNL-24). */
static void start_applets(bool erase)
{
	uint32_t sizes[CARDLANG_APPLET_SLOTS];
	uint32_t count = table == CARDLANG_APPLETS ? CARDLANG_APPLET_COUNT : 1;
	cl_status status;

	memset(slots, 0, sizeof slots);
	arena_used = 0;
	slot_count = count;
	if (slot_count == 0) {
		return;
	}
	for (uint32_t index = 0; index < slot_count; index++) {
		slots[index].status = CARDLANG_TFM_NO_ROOM;
		sizes[index] =
			table[index].size >= CL_IMAGE_HEADER ? get_le32(table[index].image + IMAGE_PERSISTENT_SIZE) : 0;
	}
	if (erase && cl_tfm_store_erase(&store) != CL_OK) {
		return;
	}
	status = cl_tfm_store_open(&store, sizes, slot_count);
	if (status != CL_OK) {
		return;
	}
	for (uint32_t index = 0; index < slot_count; index++) {
		load_slot(index);
	}
	start_boot_sessions();
}

/* Fatal failures. */

/* After a fatal failure the platform issues a security reset (RTF-9, PLT-19). Here the whole chip restarts, because the
 * memory of this partition may be what is wrong. The journal recovers at the start (JNL-22). It doesn't happen during
 * the start itself: an applet that can't start isn't available, so a fault that stays doesn't restart the device over
 * and over by itself. */
static cl_status check(cl_status status)
{
	if (status == CL_FATAL) {
		psa_panic();
	}
	return status;
}

/* Responses. */

/* The VM's result in out_vec[1], if the caller gave one. */
static void put_result(const psa_msg_t *msg, cl_result result)
{
	uint8_t bytes[CARDLANG_TFM_RESULT] = {result.kind, result.category, (uint8_t)result.code,
					      (uint8_t)(result.code >> CHAR_BIT)};
	if (msg->out_size[1] >= sizeof bytes) {
		psa_write(msg->handle, 1, bytes, sizeof bytes);
	}
}

/* The raw envelope's head (BP-53): its outcome, then an Err's code, big-endian. */
#define ENVELOPE_HEAD 3u
enum {
	ENVELOPE_OK = 0,
	ENVELOPE_APPLICATION_ERROR = 1,
	ENVELOPE_PLATFORM_ERROR = 2,
	ENVELOPE_TRAP = 3
};
enum {
	ENVELOPE_OUTCOME = 0,
	ENVELOPE_CODE_HIGH = 1,
	ENVELOPE_CODE_LOW = 2
};

/* The status words of ISO 7816 (BP-51): success, and a failure, to which a platform Err adds its code. */
#define SW_SUCCESS 0x9000u
#define SW_FAILURE 0x6F00u
#define SW_SIZE    2u

/*
 * The binding's response for a result whose data, if any, the VM wrote at data: the raw envelope (BP-53), or the data
 * and the status word (BP-51). data is response + ENVELOPE_HEAD, where the envelope's head goes before it.
 */
static psa_status_t respond(const psa_msg_t *msg, const applet_slot *slot, cl_result result, uint8_t *data)
{
	uint32_t length = result.kind == CL_RESULT_OK && result.has_count ? result.count : 0;
	if (result.kind == CL_RESULT_NONE) {
		(void)check(CL_FATAL);
	}
	put_result(msg, result);
	if (result.kind == CL_RESULT_MISUSE) {
		/* No response. */
		return PSA_SUCCESS;
	}
	if (slot->binding == BINDING_RAW) {
		uint8_t head[ENVELOPE_HEAD] = {ENVELOPE_OK, 0, 0};
		if (result.kind == CL_RESULT_ERR) {
			head[ENVELOPE_OUTCOME] = result.category == CATEGORY_APPLICATION ? ENVELOPE_APPLICATION_ERROR
											 : ENVELOPE_PLATFORM_ERROR;
			head[ENVELOPE_CODE_HIGH] = (uint8_t)(result.code >> CHAR_BIT);
			head[ENVELOPE_CODE_LOW] = (uint8_t)result.code;
		} else if (result.kind == CL_RESULT_TRAP) {
			head[ENVELOPE_OUTCOME] = ENVELOPE_TRAP;
		}
		if (msg->out_size[0] < ENVELOPE_HEAD + length) {
			return PSA_ERROR_BUFFER_TOO_SMALL;
		}
		psa_write(msg->handle, 0, head, ENVELOPE_HEAD);
		psa_write(msg->handle, 0, data, length);
		return PSA_SUCCESS;
	}
	uint16_t status_word = SW_SUCCESS;
	if (result.kind == CL_RESULT_TRAP) {
		status_word = SW_FAILURE;
	} else if (result.kind == CL_RESULT_ERR) {
		status_word =
			result.category == CATEGORY_APPLICATION ? result.code : (uint16_t)(SW_FAILURE + result.code);
	}
	uint8_t tail[SW_SIZE] = {(uint8_t)(status_word >> CHAR_BIT), (uint8_t)status_word};
	if (msg->out_size[0] < length + SW_SIZE) {
		return PSA_ERROR_BUFFER_TOO_SMALL;
	}
	psa_write(msg->handle, 0, data, length);
	psa_write(msg->handle, 0, tail, SW_SIZE);
	return PSA_SUCCESS;
}

/* Requests. */

/* Reads all of a call's request into the request buffer. A request that doesn't fit is refused, not cut short, and TF-M
 * is only asked for one that is there. */
static psa_status_t read_request(const psa_msg_t *msg, uint32_t *length)
{
	*length = 0;
	if (msg->in_size[0] > sizeof request) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	if (msg->in_size[0] > 0) {
		*length = (uint32_t)psa_read(msg->handle, 0, request, sizeof request);
	}
	return PSA_SUCCESS;
}

/* The calls. */

/* The most a ping echoes. */
#define PING_ECHO 64u

static psa_status_t ping(const psa_msg_t *msg)
{
	uint8_t echo[PING_ECHO];
	size_t length = msg->in_size[0];

	if (length > sizeof echo || msg->out_size[0] < sizeof CARDLANG_TFM_HELLO - 1u + length) {
		return PSA_ERROR_BUFFER_TOO_SMALL;
	}
	psa_write(msg->handle, 0, CARDLANG_TFM_HELLO, sizeof CARDLANG_TFM_HELLO - 1u);
	/* As in read_request, nothing is read if nothing was sent. */
	if (length > 0) {
		length = psa_read(msg->handle, 0, echo, sizeof echo);
		psa_write(msg->handle, 0, echo, length);
	}
	return PSA_SUCCESS;
}

#ifdef CL_TFM_TEST_HOOKS
static void restart(void *context)
{
	cl_tfm_store_restart((cl_tfm_store *)context);
}

/* The storage of the HAL check: one application. */
#define CHECK_STORAGE_SIZE 4096u

/* New storage with one application, the check, then the applets again, on new storage. */
static psa_status_t hal_check(const psa_msg_t *msg)
{
	static const uint32_t sizes[1] = {CHECK_STORAGE_SIZE};
	static char report[CARDLANG_TFM_MAX_MSG];
	cl_hal *hal = &slots[0].hal;
	cl_hal_check_target target = {hal, restart, &store};
	uint32_t length = 0;

	if (cl_tfm_store_erase(&store) == CL_OK && cl_tfm_store_open(&store, sizes, 1) == CL_OK &&
	    cl_tfm_hal_init(hal, &store, 0) == CL_OK) {
		length = cl_hal_check(&target, report, sizeof report);
	}
	start_applets(true);
	if (length == 0 || msg->out_size[0] < length) {
		return PSA_ERROR_GENERIC_ERROR;
	}
	psa_write(msg->handle, 0, report, length);
	return PSA_SUCCESS;
}

/* The partition's stack, which TF-M's generated code defines. At the start, what lies below the current frame is
 * filled with a pattern; the lowest byte that no longer holds it is the deepest the stack has been. */
extern uint8_t tfm_sp_cardlang_stack[];
/* stack_size in cardlang_partition.yaml. */
#define STACK_SIZE   0x1000u
#define STACK_FILL   0xA5u
/* What is left unfilled below the frame of stack_fill, for the calls it makes. */
#define STACK_MARGIN 64

static void __attribute__((noinline)) stack_fill(void)
{
	volatile uint8_t *byte = tfm_sp_cardlang_stack;
	uint8_t *end = (uint8_t *)__builtin_frame_address(0) - STACK_MARGIN;

	while (byte < end) {
		*byte++ = STACK_FILL;
	}
}

static psa_status_t stack_used(const psa_msg_t *msg)
{
	/* The size, then the most used. The target is little-endian. */
	uint32_t answer[] = {STACK_SIZE, STACK_SIZE};
	uint32_t *used = &answer[1];

	if (msg->out_size[0] < sizeof answer) {
		return PSA_ERROR_BUFFER_TOO_SMALL;
	}
	while (*used > 0 && tfm_sp_cardlang_stack[STACK_SIZE - *used] == STACK_FILL) {
		(*used)--;
	}
	psa_write(msg->handle, 0, answer, sizeof answer);
	return PSA_SUCCESS;
}
#endif

/* An applet's entry in the list, before its name: its binding, its state, its SHA-256 and the name's length. */
#define ENTRY_HEAD (2u + SHA256_SIZE + 1u)

static psa_status_t applet_list(const psa_msg_t *msg)
{
	size_t size = 0;

	for (uint32_t index = 0; index < slot_count; index++) {
		size += ENTRY_HEAD + strlen(table[index].name);
	}
	/* A psa_write past the caller's buffer would restart the device. */
	if (msg->out_size[0] < size) {
		return PSA_ERROR_BUFFER_TOO_SMALL;
	}
	for (uint32_t index = 0; index < slot_count; index++) {
		const cardlang_applet *entry = &table[index];
		const applet_slot *slot = &slots[index];
		uint8_t name_length = (uint8_t)strlen(entry->name);
		/* Its binding and its state. */
		uint8_t head[] = {slot->loaded ? slot->binding : 0, CARDLANG_TFM_NOT_LOADED};
		if (slot->loaded) {
			head[1] = slot->vm.state == CL_STATE_NOT_INSTALLED ? CARDLANG_TFM_NOT_INSTALLED
									   : CARDLANG_TFM_INSTALLED;
		} else if (slot->other_data) {
			head[1] = CARDLANG_TFM_OTHER_DATA;
		}
		psa_write(msg->handle, 0, head, sizeof head);
		psa_write(msg->handle, 0, entry->sha256, SHA256_SIZE);
		psa_write(msg->handle, 0, &name_length, 1);
		psa_write(msg->handle, 0, entry->name, name_length);
	}
	return PSA_SUCCESS;
}

#ifdef CL_TFM_TEST_HOOKS
/* Load an image into RAM, a part at a time. The applets that run meanwhile are dropped at the next start, so the part
 * of an image a loaded applet runs from never changes under it: the first part stops it. */
/* A number in a request: 4 bytes, little-endian. */
#define NUMBER_SIZE  4u
/* The byte after the size in a START that keeps the storage. */
#define KEEP_STORAGE 1u

static psa_status_t load_part(const psa_msg_t *msg)
{
	uint32_t length;
	if (read_request(msg, &length) != PSA_SUCCESS || length < NUMBER_SIZE) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	uint32_t offset = get_le32(request);
	if (offset > LOAD_MAX || length - NUMBER_SIZE > LOAD_MAX - offset) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	if (table != CARDLANG_APPLETS) {
		slot_count = 0;
	}
	memcpy(load_image + offset, request + NUMBER_SIZE, length - NUMBER_SIZE);
	return PSA_SUCCESS;
}

static psa_status_t load_start(const psa_msg_t *msg)
{
	uint32_t length;

	if (read_request(msg, &length) != PSA_SUCCESS || (length != NUMBER_SIZE && length != NUMBER_SIZE + 1u) ||
	    get_le32(request) > LOAD_MAX) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	if (msg->out_size[0] < sizeof slots[0].status) {
		return PSA_ERROR_BUFFER_TOO_SMALL;
	}
	load_entry.size = get_le32(request);
	table = &load_entry;
	start_applets(length == NUMBER_SIZE || request[NUMBER_SIZE] != KEEP_STORAGE);
	psa_write(msg->handle, 0, &slots[0].status, 1);
	return PSA_SUCCESS;
}
#endif

static psa_status_t install(const psa_msg_t *msg, applet_slot *slot, uint8_t *data)
{
	uint8_t identity[CL_TFM_IDENTITY];
	cl_result result;

	if (!identity_of((uint32_t)(slot - slots), identity)) {
		return PSA_ERROR_GENERIC_ERROR;
	}
	if (check(install_slot(slot, identity, &result)) != CL_OK) {
		return PSA_ERROR_STORAGE_FAILURE;
	}
	return respond(msg, slot, result, data);
}

/* A security reset (RTF-9): as a session end, for every applet whose session the normal world controls. */
static psa_status_t reset_all(void)
{
	for (uint32_t index = 0; index < slot_count; index++) {
		if (slots[index].loaded && !table[index].session_at_boot) {
			cl_vm_security_reset(&slots[index].vm);
			cl_tfm_store_wipe(&store);
		}
	}
	return PSA_SUCCESS;
}

/* A call to an applet starts with the applet's index; a command's then has its response capacity. */
#define APPLET_INDEX 1u
#define COMMAND_HEAD (APPLET_INDEX + 2u)

/* On SELECT: the first after a deselection starts a session (BP-56), then on_select. */
static psa_status_t select_applet(const psa_msg_t *msg, applet_slot *slot, uint8_t *data)
{
	if (slot->deselected) {
		slot->deselected = false;
		cl_result result = cl_vm_session_start(&slot->vm);
		if (result.kind != CL_RESULT_OK) {
			return respond(msg, slot, result, data);
		}
	}
	return respond(msg, slot, cl_vm_select(&slot->vm, data, SELECT_CAPACITY), data);
}

static psa_status_t command_applet(const psa_msg_t *msg, applet_slot *slot, uint32_t length, uint8_t *data)
{
	if (length < COMMAND_HEAD) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	uint32_t capacity = (uint32_t)request[APPLET_INDEX] | ((uint32_t)request[APPLET_INDEX + 1u] << CHAR_BIT);
	if (capacity > CARDLANG_TFM_MAX_MSG) {
		return PSA_ERROR_INVALID_ARGUMENT;
	}
	return respond(msg, slot,
		       cl_vm_command(&slot->vm, request + COMMAND_HEAD, length - COMMAND_HEAD, data, capacity), data);
}

#ifdef CL_TFM_TEST_HOOKS
/* The instructions the applet's last entry used. */
static psa_status_t budget_used(const psa_msg_t *msg, const applet_slot *slot)
{
	uint8_t bytes[NUMBER_SIZE];
	uint32_t used = slot->vm.budget_cfg - slot->vm.budget;

	if (msg->out_size[0] < sizeof bytes) {
		return PSA_ERROR_BUFFER_TOO_SMALL;
	}
	bytes[0] = (uint8_t)used;
	bytes[SECOND] = (uint8_t)(used >> (SECOND * CHAR_BIT));
	bytes[THIRD] = (uint8_t)(used >> (THIRD * CHAR_BIT));
	bytes[FOURTH] = (uint8_t)(used >> (FOURTH * CHAR_BIT));
	psa_write(msg->handle, 0, bytes, NUMBER_SIZE);
	return PSA_SUCCESS;
}

/* The calls of a test build to an applet. */
static psa_status_t call_test_hook(const psa_msg_t *msg, applet_slot *slot, uint32_t length)
{
	switch (msg->type) {
	case CARDLANG_TFM_SEED:
		return cl_hal_test_seed(&slot->hal, request + APPLET_INDEX, length - APPLET_INDEX) == CL_OK
			       ? PSA_SUCCESS
			       : PSA_ERROR_INVALID_ARGUMENT;
	case CARDLANG_TFM_INTERRUPT:
		if (length < APPLET_INDEX + NUMBER_SIZE) {
			return PSA_ERROR_INVALID_ARGUMENT;
		}
		(void)cl_hal_test_interrupt_commit(&slot->hal, get_le32(request + APPLET_INDEX));
		return PSA_SUCCESS;
	case CARDLANG_TFM_BUDGET:
		return budget_used(msg, slot);
	default:
		return PSA_ERROR_NOT_SUPPORTED;
	}
}
#endif

/* Whether a call would install an applet, or start or end its session. */
static bool is_lifecycle_call(int32_t type)
{
	switch (type) {
	case CARDLANG_TFM_INSTALL:
	case CARDLANG_TFM_SESSION_START:
	case CARDLANG_TFM_SESSION_END:
	case CARDLANG_TFM_DESELECT:
		return true;
	default:
		return false;
	}
}

static psa_status_t call_applet(const psa_msg_t *msg, applet_slot *slot, uint32_t length)
{
	uint8_t *data = response + ENVELOPE_HEAD;

	if (table[slot - slots].session_at_boot && is_lifecycle_call(msg->type)) {
		return PSA_ERROR_NOT_PERMITTED;
	}

	switch (msg->type) {
	case CARDLANG_TFM_INSTALL:
		return slot->vm.state == CL_STATE_NOT_INSTALLED ? install(msg, slot, data) : PSA_ERROR_ALREADY_EXISTS;
	case CARDLANG_TFM_SESSION_START:
		slot->deselected = false;
		return respond(msg, slot, cl_vm_session_start(&slot->vm), data);
	case CARDLANG_TFM_SESSION_END:
		cl_vm_session_end(&slot->vm);
		return PSA_SUCCESS;
	case CARDLANG_TFM_DESELECT:
		/* BP-56. */
		cl_vm_session_end(&slot->vm);
		slot->deselected = true;
		return PSA_SUCCESS;
	case CARDLANG_TFM_SELECT:
		return select_applet(msg, slot, data);
	case CARDLANG_TFM_COMMAND:
		return command_applet(msg, slot, length, data);
	default:
#ifdef CL_TFM_TEST_HOOKS
		return call_test_hook(msg, slot, length);
#else
		return PSA_ERROR_NOT_SUPPORTED;
#endif
	}
}

/* One call to an applet. What it left in the buffers is gone before another applet runs. */
static psa_status_t serve_applet(const psa_msg_t *msg)
{
	uint32_t length;
	psa_status_t status = read_request(msg, &length);
	bool was_down = store.is_down;

	if (status != PSA_SUCCESS) {
		return status;
	}
	status = PSA_ERROR_DOES_NOT_EXIST;
	if (length >= APPLET_INDEX && request[0] < slot_count && slots[request[0]].loaded) {
		applet_slot *slot = &slots[request[0]];
		status = call_applet(msg, slot, length);
		if (store.is_down && !was_down) {
			/* A failure the VM had no result for. */
			(void)check(CL_FATAL);
		}
		cl_tfm_store_wipe(&store);
	}
	memset(request, 0, sizeof request);
	memset(response, 0, sizeof response);
	return status;
}

#ifdef CL_TFM_DEMO
/* A flash that doesn't answer is as fatal for the journal's view as for an applet. */
static psa_status_t check_storage(psa_status_t status)
{
	if (status == PSA_ERROR_STORAGE_FAILURE) {
		(void)check(CL_FATAL);
	}
	return status;
}
#endif

static psa_status_t serve(const psa_msg_t *msg)
{
	switch (msg->type) {
	case CARDLANG_TFM_PING:
		return ping(msg);
	case CARDLANG_TFM_APPLETS:
		return applet_list(msg);
	case CARDLANG_TFM_RESET:
		return reset_all();
	case CARDLANG_TFM_INSTALL:
	case CARDLANG_TFM_SESSION_START:
	case CARDLANG_TFM_SESSION_END:
	case CARDLANG_TFM_COMMAND:
	case CARDLANG_TFM_SELECT:
	case CARDLANG_TFM_DESELECT:
		return serve_applet(msg);
#ifdef CL_TFM_TEST_HOOKS
	case CARDLANG_TFM_SEED:
	case CARDLANG_TFM_INTERRUPT:
	case CARDLANG_TFM_BUDGET:
		return serve_applet(msg);
	case CARDLANG_TFM_HAL_CHECK:
		return hal_check(msg);
	case CARDLANG_TFM_STACK:
		return stack_used(msg);
	case CARDLANG_TFM_LOAD:
		return load_part(msg);
	case CARDLANG_TFM_START:
		return load_start(msg);
#endif
#ifdef CL_TFM_DEMO
	case CARDLANG_TFM_JOURNAL:
		return check_storage(cl_tfm_show_journal(&store, msg));
	case CARDLANG_TFM_CUT:
		return cl_tfm_cut_commit(&store, msg);
#endif
	default:
		return PSA_ERROR_NOT_SUPPORTED;
	}
}

void cardlang_partition_main(void)
{
	psa_msg_t msg;

#ifdef CL_TFM_TEST_HOOKS
	stack_fill();
#endif
	start_applets(false);
	for (;;) {
		psa_signal_t signals = psa_wait(PSA_WAIT_ANY, PSA_BLOCK);
		if ((signals & CARDLANG_SERVICE_SIGNAL) != 0 && psa_get(CARDLANG_SERVICE_SIGNAL, &msg) == PSA_SUCCESS) {
			psa_reply(msg.handle, serve(&msg));
		}
	}
}
