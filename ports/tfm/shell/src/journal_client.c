/*
 * journal_client.c - the client of the journal's calls in a demo build (journal_client.h). Their numbers are 32-bit
 * little-endian words, which both worlds of the chip can use as they are.
 */
#include "journal_client.h"

#include <string.h>

#include "cardlang_tfm.h"
#include "psa_manifest/sid.h"

#define REGION_MAX_WORDS                                                                                               \
	(CARDLANG_TFM_REGION_WORDS + CL_REGION_MAX_BASE * CARDLANG_TFM_BASE_WORDS +                                    \
	 CL_REGION_MAX_LOG * CARDLANG_TFM_LOG_WORDS)

/* A log sector and a first record. */
#define RECORDS_REQUEST_WORDS 2U

_Static_assert(sizeof(cl_log_record) == CARDLANG_TFM_RECORD_WORDS * sizeof(uint32_t), "a record is its words");

static void read_base_sector(const uint32_t *words, cl_base_sector *sector)
{
	sector->has_page = words[CARDLANG_TFM_BASE_HAS_PAGE] != 0U;
	sector->page = words[CARDLANG_TFM_BASE_PAGE];
	sector->version = words[CARDLANG_TFM_BASE_VERSION];
	sector->applied = words[CARDLANG_TFM_BASE_APPLIED];
}

psa_status_t cl_journal_read_region(cl_region *region)
{
	static uint32_t words[REGION_MAX_WORDS];
	const uint32_t *next = &words[CARDLANG_TFM_REGION_WORDS];
	psa_outvec output = {words, sizeof words};
	psa_status_t status = psa_call(CARDLANG_SERVICE_HANDLE, CARDLANG_TFM_JOURNAL, NULL, 0, &output, 1);

	if (status != PSA_SUCCESS) {
		return status;
	}
	region->memory = words[CARDLANG_TFM_REGION_MEMORY_KIND];
	region->sector_size = words[CARDLANG_TFM_REGION_SECTOR_SIZE];
	region->program_unit = words[CARDLANG_TFM_REGION_PROGRAM_UNIT];
	region->base_count = words[CARDLANG_TFM_REGION_BASE_SECTORS];
	region->log_count = words[CARDLANG_TFM_REGION_LOG_SECTORS];
	region->next_commit = words[CARDLANG_TFM_REGION_NEXT_TAG];
	if (region->base_count > CL_REGION_MAX_BASE || region->log_count > CL_REGION_MAX_LOG) {
		return PSA_ERROR_GENERIC_ERROR;
	}

	for (uint32_t i = 0; i < region->base_count; i++) {
		read_base_sector(next, &region->base[i]);
		next += CARDLANG_TFM_BASE_WORDS;
	}
	for (uint32_t i = 0; i < region->log_count; i++) {
		region->log[i].state = next[CARDLANG_TFM_LOG_STATE];
		region->log[i].number = next[CARDLANG_TFM_LOG_NUMBER];
		next += CARDLANG_TFM_LOG_WORDS;
	}
	return PSA_SUCCESS;
}

psa_status_t cl_journal_read_records(uint32_t log_sector, uint32_t first, cl_log_record *records, uint32_t room,
				     uint32_t *count)
{
	const uint32_t request[RECORDS_REQUEST_WORDS] = {log_sector, first};
	psa_invec input = {request, sizeof request};
	psa_outvec output = {records, room * sizeof *records};
	psa_status_t status = psa_call(CARDLANG_SERVICE_HANDLE, CARDLANG_TFM_JOURNAL, &input, 1, &output, 1);

	*count = status == PSA_SUCCESS ? (uint32_t)(output.len / sizeof *records) : 0;
	return status;
}

psa_status_t cl_journal_cut_commit(uint32_t place)
{
	psa_invec input = {&place, sizeof place};

	return psa_call(CARDLANG_SERVICE_HANDLE, CARDLANG_TFM_CUT, &input, 1, NULL, 0);
}
