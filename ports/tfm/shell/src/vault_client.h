/*
 * vault_client.h - the normal world's client of the device vault (examples/device-vault/), an applet in the CARDLANG
 * partition. It builds the vault's requests, calls the partition and reads the answers.
 */
#ifndef CARDLANG_VAULT_CLIENT_H
#define CARDLANG_VAULT_CLIENT_H

#include <stdbool.h>
#include <stdint.h>

/* The largest message the profile promises (BP-48), and room for what the service adds to it. */
#define CL_VAULT_MESSAGE_SIZE 1288U

/* Room for the vault's version and the 0 that ends it. */
#define CL_VAULT_VERSION_SIZE 24U

/** What a call to the vault came to. */
typedef enum {
	CL_VAULT_OK,
	/** The firmware doesn't hold the vault, or can't run it on the data that is stored. */
	CL_VAULT_UNAVAILABLE,
	/** TF-M didn't carry the call: cl_vault.service_status has its status. */
	CL_VAULT_NOT_CALLED,
	/** The vault answered with one of its errors: cl_vault.error_code has its number. */
	CL_VAULT_REFUSED,
	/** The vault ended without an answer, or with one that isn't as its README says. */
	CL_VAULT_BAD_ANSWER
} cl_vault_status;

/** The connection to the vault. */
typedef struct {
	/** The vault's number in the partition's applet table. */
	uint8_t applet;
	/** The psa_status_t of the last call. */
	int32_t service_status;
	/** The vault's last error. */
	uint16_t error_code;
	uint8_t request[CL_VAULT_MESSAGE_SIZE];
	uint8_t response[CL_VAULT_MESSAGE_SIZE];
} cl_vault;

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

/**
 * Finds the vault in the partition, which has installed it and started its session when the device started.
 *
 * @param vault the connection, which the call fills. After a failure it can't be used.
 */
cl_vault_status cl_vault_open(cl_vault *vault);

/**
 * Reads the vault's state.
 *
 * @param vault an open connection.
 * @param info  the state. After a failure its contents mean nothing.
 */
cl_vault_status cl_vault_get_info(cl_vault *vault, cl_vault_info *info);

#endif
