/*
 * native_catalog.h - the natives by number (vm/bytecode.md section 5), how a native reads its arguments, and the
 * families of natives, each in a file of its own.
 *
 * Each family is a function of its own, so that only one family's locals are on the C stack at a time.
 */
#ifndef CL_NATIVE_CATALOG_H
#define CL_NATIVE_CATALOG_H

#include "native_views.h"

/* The natives of the Base Profile, by number (isa.py). */
enum {
	CL_NATIVE_KEY_GENERATE = 1,
	CL_NATIVE_KEY_IMPORT = 2,
	CL_NATIVE_KEY_EXPORT_PUBLIC = 3,
	CL_NATIVE_KEY_DELETE = 4,
	CL_NATIVE_DIGEST = 5,
	CL_NATIVE_MAC = 6,
	CL_NATIVE_SIGN = 7,
	CL_NATIVE_VERIFY = 8,
	CL_NATIVE_AGREE = 9,
	CL_NATIVE_DERIVE = 10,
	CL_NATIVE_ENCRYPT = 11,
	CL_NATIVE_DECRYPT = 12,
	CL_NATIVE_BEGIN_DIGEST = 13,
	CL_NATIVE_BEGIN_MAC = 14,
	CL_NATIVE_BEGIN_SIGN = 15,
	CL_NATIVE_BEGIN_VERIFY = 16,
	CL_NATIVE_UPDATE = 17,
	CL_NATIVE_FINISH = 18,
	CL_NATIVE_FINISH_VERIFY = 19,
	CL_NATIVE_CANCEL = 20,
	CL_NATIVE_RANDOM_FILL = 21,
	CL_NATIVE_CBOR_VALIDATE = 22,
	CL_NATIVE_CBOR_HEAD = 23,
	CL_NATIVE_CBOR_SKIP = 24,
	CL_NATIVE_CBOR_WRITE_HEAD = 25,
	CL_NATIVE_CBOR_WRITE_INT = 26,
	CL_NATIVE_TLV_HEAD = 27,
	CL_NATIVE_TLV_SKIP = 28,
	CL_NATIVE_TLV_VALIDATE = 29,
	CL_NATIVE_DER_WRITE_HEAD = 30,
	CL_NATIVE_DER_WRITE_INTEGER = 31,
	CL_NATIVE_DER_INTEGER_SIZE = 32,
	CL_NATIVE_CBOR_WRITE_STRING = 33,
	CL_NATIVE_CBOR_WRITE_BOOL = 34,
	CL_NATIVE_SIGN_DIGEST = 35,
	CL_NATIVE_VERIFY_DIGEST = 36,
	CL_NATIVE_ENCRYPT_AEAD = 37,
	CL_NATIVE_DECRYPT_AEAD = 38,
	CL_BASE_NATIVES = CL_NATIVE_DECRYPT_AEAD
};

/*
 * A native's argument cells, as NATIVE popped them, read in the order of its signature (BC-34). A native that writes
 * a struct has the address of the struct's slot as its last cell.
 */
typedef struct {
	const uint32_t *cells;
	uint32_t next;
} cl_arguments;

/** The next argument, a scalar: a u32, a bool, an enum's ordinal, or an address. */
static inline uint32_t cl_take_scalar(cl_arguments *arguments)
{
	uint32_t cell = arguments->cells[arguments->next];
	arguments->next++;
	return cell;
}

/** The next argument, a view. */
static inline cl_view cl_take_view(cl_arguments *arguments)
{
	cl_view view;
	view.address = cl_take_scalar(arguments);
	view.length = cl_take_scalar(arguments);
	return view;
}

/*
 * The families. Each runs the native number with its argument cells, and gives its cell result through result, if it
 * has one. It returns 0, a trap, or a platform error. Each native is called from one place in its family, so that
 * the compiler puts it into the family's frame, and reads its arguments at fixed places.
 */

/** card.key (BP-18 to BP-25), in natives_keys.c. */
int cl_natives_keys(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result);

/** One-shot cryptography (BP-29), in natives_one_shot.c. */
int cl_natives_one_shot(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result);

/** Multi-part cryptography and randomness (BP-31, BP-32), in natives_multi_part.c. */
int cl_natives_multi_part(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result);

/** CBOR, BER-TLV and DER (BP-34 to BP-46), in natives_codecs.c. */
int cl_natives_codecs(cl_vm *vm, uint16_t number, const uint32_t *cells, uint32_t *result);

#endif
