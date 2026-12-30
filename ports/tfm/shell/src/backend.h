/*
 * backend.h - plays the server that sends the device commands, with a demo key that anyone can read here. In a product
 * the backend's private key is on the server, and never on a device.
 */
#ifndef CARDLANG_BACKEND_H
#define CARDLANG_BACKEND_H

#include <stddef.h>
#include <stdint.h>

#include "psa/crypto.h"
#include "vault_client.h"

/* The longest payload that the demo signs. */
#define CL_BACKEND_PAYLOAD_SIZE 256U

/* The longest ECDSA signature with P-256, in DER. */
#define CL_BACKEND_SIGNATURE_SIZE 72U

/** A signed command, as it would come over the network. */
typedef struct {
	uint8_t payload[CL_BACKEND_PAYLOAD_SIZE];
	size_t payload_length;
	uint32_t sequence;
	/** In DER. */
	uint8_t signature[CL_BACKEND_SIGNATURE_SIZE];
	size_t signature_length;
} cl_backend_message;

/** Gives the backend's public key, for the vault. */
psa_status_t cl_backend_get_public_key(uint8_t point[CL_VAULT_POINT_SIZE]);

/**
 * Signs a command for one device, with the next sequence number. The last number is in TF-M's internal trusted storage,
 * as a server would remember it.
 *
 * @param device         the device's public key.
 * @param payload        what the command says.
 * @param payload_length its length, up to CL_BACKEND_PAYLOAD_SIZE.
 * @param message        the signed command. After a failure its contents mean nothing.
 */
psa_status_t cl_backend_sign(const uint8_t device[CL_VAULT_POINT_SIZE], const uint8_t *payload, size_t payload_length,
			     cl_backend_message *message);

#endif
