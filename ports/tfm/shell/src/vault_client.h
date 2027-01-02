/*
 * vault_client.h - the normal world's client of the device vault (examples/device-vault/), an applet in the CARDLANG
 * partition. It builds the vault's requests, calls the partition and reads the answers.
 *
 * What each command does is in the vault's README. The functions here return its answer, or how the call failed. After
 * a failure, the results mean nothing.
 */
#ifndef CARDLANG_VAULT_CLIENT_H
#define CARDLANG_VAULT_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The largest message the profile promises (BP-48), and room for what the service adds to it. */
#define CL_VAULT_MESSAGE_SIZE 1288U

/* Room for the vault's version and the 0 that ends it. */
#define CL_VAULT_VERSION_SIZE 24U

/* A P-256 public key: a byte 04, then the two coordinates. */
#define CL_VAULT_POINT_SIZE 65U

/* SHA-256: of a message to sign, or a PCR's value. */
#define CL_VAULT_DIGEST_SIZE 32U

/* A nonce, for an attestation. */
#define CL_VAULT_MIN_NONCE 16U
#define CL_VAULT_MAX_NONCE 64U

/* What an attestation and a backend's command start with, before they are signed. */
#define CL_VAULT_ATTEST_LABEL  "CardLang device-vault attest v1"
#define CL_VAULT_COMMAND_LABEL "CardLang device-vault command v1"

/* A sealed blob is this much longer than its data, and longer still if it's sealed to PCRs. */
#define CL_VAULT_BLOB_OVERHEAD      35U
#define CL_VAULT_BLOB_PCR_OVERHEAD  67U
/* Where a blob says which counter it's tied to. */
#define CL_VAULT_BLOB_COUNTER       1U
/* Where a blob has that counter's value when it was sealed, big-endian. */
#define CL_VAULT_BLOB_COUNTER_VALUE 2U

/** What a call to the vault came to. */
typedef enum {
	CL_VAULT_OK,
	/** The firmware doesn't hold the vault, or can't run it on the data that is stored. */
	CL_VAULT_UNAVAILABLE,
	/** The request doesn't fit in a message. The vault wasn't called. */
	CL_VAULT_TOO_LONG,
	/** TF-M didn't carry the call: cl_vault.service_status has its status. */
	CL_VAULT_NOT_CALLED,
	/** The vault answered with one of its errors: cl_vault.error_code has it. */
	CL_VAULT_REFUSED,
	/** The vault ended without an answer, or with one that isn't as its README says. */
	CL_VAULT_BAD_ANSWER
} cl_vault_status;

/** The vault's errors. */
typedef enum {
	CL_VAULT_ERROR_MALFORMED = 1,
	CL_VAULT_ERROR_UNSUPPORTED_COMMAND,
	CL_VAULT_ERROR_NOT_PROVISIONED,
	CL_VAULT_ERROR_LOCKED,
	CL_VAULT_ERROR_NO_BACKEND_KEY,
	CL_VAULT_ERROR_BAD_COUNTER,
	CL_VAULT_ERROR_COUNTER_EXHAUSTED,
	CL_VAULT_ERROR_NOT_HIGHER,
	CL_VAULT_ERROR_BAD_BLOB,
	CL_VAULT_ERROR_ROLLED_BACK,
	CL_VAULT_ERROR_BAD_SIGNATURE,
	CL_VAULT_ERROR_REPLAYED,
	CL_VAULT_ERROR_RESPONSE_TOO_SMALL,
	CL_VAULT_ERROR_BAD_PCR,
	CL_VAULT_ERROR_PCR_MISMATCH
} cl_vault_error;

/** The connection to the vault. */
typedef struct {
	/** The vault's number in the partition's applet table. */
	uint8_t applet;
	/** The psa_status_t of the last call. */
	int32_t service_status;
	/** The vault's last error, a cl_vault_error. */
	uint16_t error_code;
	/** If it isn't NULL, it's called when the vault has answered, before the client reads the answer. It may call
	 * the partition, but not this vault. */
	void (*on_answer)(void *context);
	void *on_answer_context;
	uint8_t request[CL_VAULT_MESSAGE_SIZE];
	uint8_t response[CL_VAULT_MESSAGE_SIZE];
} cl_vault;

/** Bytes that the vault answered. They are in the connection's response buffer, until its next call. */
typedef struct {
	const uint8_t *data;
	size_t length;
} cl_vault_bytes;

/** The vault's state. */
typedef struct {
	/** The applet's name and version, as text. */
	char version[CL_VAULT_VERSION_SIZE];
	/** Provisioning is over, for good. */
	bool is_locked;
	uint32_t signature_count;
	uint32_t counter_count;
	uint32_t pcr_count;
} cl_vault_info;

/** A command that the backend signed. */
typedef struct {
	const uint8_t *payload;
	size_t payload_length;
	uint32_t sequence;
	/** In DER. */
	const uint8_t *signature;
	size_t signature_length;
} cl_vault_command;

/**
 * Finds the vault in the partition, which has installed it and started its session when the device started.
 *
 * @param vault the connection, which the call fills. After a failure it can't be used.
 */
cl_vault_status cl_vault_open(cl_vault *vault);

/** The name that the vault's README gives one of its errors. */
const char *cl_vault_error_name(uint16_t error_code);

/** Reads the vault's state. */
cl_vault_status cl_vault_get_info(cl_vault *vault, cl_vault_info *info);

/** Reads the device's public key. */
cl_vault_status cl_vault_get_public_key(cl_vault *vault, uint8_t point[CL_VAULT_POINT_SIZE]);

/** Makes a certificate signing request for the device's key, in DER. Only before the lock. */
cl_vault_status cl_vault_make_csr(cl_vault *vault, const char *common_name, cl_vault_bytes *csr);

/** Sets the backend's public key. Only before the lock. */
cl_vault_status cl_vault_set_backend_key(cl_vault *vault, const uint8_t point[CL_VAULT_POINT_SIZE]);

/** Ends the provisioning, for good. */
cl_vault_status cl_vault_lock(cl_vault *vault);

/** Signs a digest with the device's key. The signature is in DER. This and what follows work only after the lock. */
cl_vault_status cl_vault_sign(cl_vault *vault, const uint8_t digest[CL_VAULT_DIGEST_SIZE], cl_vault_bytes *signature);

/**
 * Signs CL_VAULT_ATTEST_LABEL, a server's nonce, and the signature count in 4 bytes, big-endian.
 *
 * @param vault           an open connection.
 * @param nonce           of CL_VAULT_MIN_NONCE to CL_VAULT_MAX_NONCE bytes.
 * @param nonce_length    its length.
 * @param signature       the signature, in DER.
 * @param signature_count the signature count that it signs.
 */
cl_vault_status cl_vault_attest(cl_vault *vault, const uint8_t *nonce, size_t nonce_length, cl_vault_bytes *signature,
				uint32_t *signature_count);

/**
 * Seals data, so that only this vault opens it.
 *
 * @param vault       an open connection.
 * @param data        the data.
 * @param length      its length.
 * @param counter     raising this counter retires the blob.
 * @param pcrs        bit k is set if the blob opens only while PCR k has its present value.
 * @param blob        what to keep.
 */
cl_vault_status cl_vault_seal(cl_vault *vault, const uint8_t *data, size_t length, uint32_t counter, uint32_t pcrs,
			      cl_vault_bytes *blob);

/** Opens a sealed blob. */
cl_vault_status cl_vault_unseal(cl_vault *vault, const uint8_t *blob, size_t length, cl_vault_bytes *data);

/** Reads a counter. */
cl_vault_status cl_vault_read_counter(cl_vault *vault, uint32_t counter, uint32_t *value);

/** Adds 1 to a counter, and gives its new value. */
cl_vault_status cl_vault_increment_counter(cl_vault *vault, uint32_t counter, uint32_t *value);

/** Raises a counter to a higher value. */
cl_vault_status cl_vault_raise_counter(cl_vault *vault, uint32_t counter, uint32_t value);

/** Checks a command of the backend's, and that it's newer than the last. Gives the SHA-256 of its payload. */
cl_vault_status cl_vault_verify_command(cl_vault *vault, const cl_vault_command *command,
					uint8_t digest[CL_VAULT_DIGEST_SIZE]);

/** Reads a PCR. */
cl_vault_status cl_vault_read_pcr(cl_vault *vault, uint32_t pcr, uint8_t value[CL_VAULT_DIGEST_SIZE]);

/** Extends a PCR with a measurement, and gives its new value. */
cl_vault_status cl_vault_extend_pcr(cl_vault *vault, uint32_t pcr, const uint8_t measurement[CL_VAULT_DIGEST_SIZE],
				    uint8_t value[CL_VAULT_DIGEST_SIZE]);

#endif
