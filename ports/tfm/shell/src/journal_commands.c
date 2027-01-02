/*
 * journal_commands.c - the shell's `journal` commands: what the storage journal has in its flash, what each command of
 * the vault adds to it, and what a power cut leaves.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

#include "journal_client.h"
#include "shell_vault.h"

/* How many records are read at a time. */
#define RECORDS_AT_A_TIME 16U

/* Without a sector's number, `journal show` prints only the last records of a sector. */
#define LAST_RECORDS 10U

/* An applet has two partitions in the journal: its data, then the list of its keys. */
#define PARTITIONS_OF_AN_APPLET 2U

/* A transaction that goes on in a new log sector has its next segment there first, or behind a retry record. */
#define RECORDS_TO_CONTINUE 2U

#define NO_SECTOR UINT32_MAX
#define NO_COMMIT 0U

#define ONE_ARGUMENT 2

/* Segments that were printed, and whose commit hasn't been. */
typedef struct {
	uint32_t commit;
	uint32_t count;
} open_commit;

/* What `journal watch` has shown so far: the region then, and how many records its current log sector had. */
static struct {
	bool is_on;
	cl_region region;
	uint32_t record_count;
} watch;

static int report(const struct shell *shell, psa_status_t status)
{
	if (status == PSA_SUCCESS) {
		return 0;
	}
	if (status == PSA_ERROR_NOT_SUPPORTED) {
		shell_error(shell,
			    "This firmware can't show its journal, because it's built without CARDLANG_TFM_DEMO.");
	} else {
		shell_error(shell, "TF-M refused the call, with status %d.", (int)status);
	}
	return -EIO;
}

/*
 * Records.
 */

static void print_segment(const struct shell *shell, const cl_log_record *record)
{
	const char *partition = record->partition % PARTITIONS_OF_AN_APPLET == 0U ? "data" : "keys";
	const char *commits = record->type == CL_LOG_COMMITTED_SEGMENT ? ", commits itself" : "";

	shell_print(shell, "  at %4u  segment of %-5u  %s, %u %s at %u%s", (unsigned int)record->position,
		    (unsigned int)record->commit, partition, (unsigned int)record->length,
		    record->length == 1U ? "byte" : "bytes", (unsigned int)record->offset, commits);
}

static void print_record(const struct shell *shell, const cl_log_record *record)
{
	unsigned int position = (unsigned int)record->position;
	unsigned int commit = (unsigned int)record->commit;

	switch (record->type) {
	case CL_LOG_SEGMENT:
	case CL_LOG_COMMITTED_SEGMENT:
		print_segment(shell, record);
		break;
	case CL_LOG_COMMIT:
		shell_print(shell, "  at %4u  COMMIT %-9u  of %u %s", position, commit, (unsigned int)record->number,
			    record->number == 1U ? "segment" : "segments");
		break;
	case CL_LOG_CANCEL:
		shell_print(shell, "  at %4u  cancel of %-6u  update %u doesn't count", position, commit,
			    (unsigned int)record->number);
		break;
	case CL_LOG_RETRY:
		shell_print(shell, "  at %4u  the next record is a copy of the one at %u in log sector #%u", position,
			    (unsigned int)record->offset, (unsigned int)record->number);
		break;
	case CL_LOG_SEAL:
		shell_print(shell, "  at %4u  seal: the copy of %u is complete", position, commit);
		break;
	case CL_LOG_STOP:
		shell_print(shell, "  at %4u  stop: the start after a power cut ended this sector's log here",
			    position);
		break;
	default:
		shell_print(shell, "  at %4u  NOT A VALID RECORD: the log ends here, and this change doesn't count",
			    position);
		break;
	}
}

/* Says that the segments counted so far have no commit, and forgets them. */
static void print_missing_commit(const struct shell *shell, open_commit *open)
{
	if (open->commit != NO_COMMIT) {
		shell_print(
			shell,
			"  Commit %u is missing, so its %u segments don't count. The data is as it was before them.",
			(unsigned int)open->commit, (unsigned int)open->count);
	}
	*open = (open_commit){0};
}

/* Follows the records in the order of the log, to notice segments without their commit. */
static void follow_record(const struct shell *shell, const cl_log_record *record, open_commit *open)
{
	bool belongs_to_commit =
		record->type != CL_LOG_RETRY && record->type != CL_LOG_STOP && record->type != CL_LOG_BROKEN;

	if (belongs_to_commit && record->commit != open->commit) {
		print_missing_commit(shell, open);
	}
	if (record->type == CL_LOG_SEGMENT) {
		open->commit = record->commit;
		open->count++;
	} else if (record->type == CL_LOG_COMMIT) {
		*open = (open_commit){0};
	}
}

/* Prints a log sector's records from the first-th on. Gives the number of records it has. */
static psa_status_t print_records(const struct shell *shell, uint32_t log_sector, uint32_t first, open_commit *open,
				  uint32_t *total)
{
	static cl_log_record records[RECORDS_AT_A_TIME];
	uint32_t count = RECORDS_AT_A_TIME;

	*total = first;
	while (count == RECORDS_AT_A_TIME) {
		psa_status_t status = cl_journal_read_records(log_sector, *total, records, RECORDS_AT_A_TIME, &count);

		if (status != PSA_SUCCESS) {
			return status;
		}
		for (uint32_t i = 0; i < count; i++) {
			follow_record(shell, &records[i], open);
			print_record(shell, &records[i]);
		}
		*total += count;
	}
	return PSA_SUCCESS;
}

static psa_status_t count_records(uint32_t log_sector, uint32_t *total)
{
	static cl_log_record records[RECORDS_AT_A_TIME];
	uint32_t count = RECORDS_AT_A_TIME;

	*total = 0;
	while (count == RECORDS_AT_A_TIME) {
		psa_status_t status = cl_journal_read_records(log_sector, *total, records, RECORDS_AT_A_TIME, &count);

		if (status != PSA_SUCCESS) {
			return status;
		}
		*total += count;
	}
	return PSA_SUCCESS;
}

/*
 * The region.
 */

/* Of the log sectors with a number above a given one, the one with the lowest, or NO_SECTOR. */
static uint32_t next_log_sector(const cl_region *region, uint32_t number)
{
	uint32_t next = NO_SECTOR;

	for (uint32_t i = 0; i < region->log_count; i++) {
		bool is_later = region->log[i].number > number;

		if (is_later && (next == NO_SECTOR || region->log[i].number < region->log[next].number)) {
			next = i;
		}
	}
	return next;
}

static uint32_t current_log_sector(const cl_region *region)
{
	for (uint32_t i = 0; i < region->log_count; i++) {
		if (region->log[i].state == CL_LOG_SECTOR_CURRENT) {
			return i;
		}
	}
	return NO_SECTOR;
}

/* Prints a log sector's state, or that of a whole row of sectors that haven't been used. Gives the next one's place. */
static uint32_t print_log_sectors(const struct shell *shell, const cl_region *region, uint32_t log_sector)
{
	static const char *const states[] = {
		[CL_LOG_SECTOR_FREE] = "free, to be used again",
		[CL_LOG_SECTOR_IN_USE] = "has changes that aren't in the pages yet",
		[CL_LOG_SECTOR_CURRENT] = "is being written",
	};
	const cl_log_sector *sector = &region->log[log_sector];
	uint32_t next = log_sector + 1U;

	if (sector->number != 0U) {
		const char *state = sector->state < ARRAY_SIZE(states) ? states[sector->state] : "";

		shell_print(shell, "  sector %-2u  #%u, %s", (unsigned int)(region->base_count + log_sector),
			    (unsigned int)sector->number, state);
		return next;
	}
	while (next < region->log_count && region->log[next].number == 0U) {
		next++;
	}
	shell_print(shell, "  sectors %u to %u: not used yet", (unsigned int)(region->base_count + log_sector),
		    (unsigned int)(region->base_count + next - 1U));
	return next;
}

static void print_region(const struct shell *shell, const cl_region *region)
{
	const char *memory =
		region->memory == CL_REGION_FLASH ? "flash" : "memory that is written over in place, like RRAM";

	shell_print(shell, "%u sectors of %u bytes, in %s.", (unsigned int)(region->base_count + region->log_count),
		    (unsigned int)region->sector_size, memory);
	shell_print(shell, "The pages have the stored data, up to the last checkpoint:");
	for (uint32_t i = 0; i < region->base_count; i++) {
		const cl_base_sector *sector = &region->base[i];

		if (sector->has_page) {
			shell_print(shell, "  sector %-2u  page %u, version %u, with the commits up to %u",
				    (unsigned int)i, (unsigned int)sector->page, (unsigned int)sector->version,
				    (unsigned int)sector->applied);
		} else {
			shell_print(shell, "  sector %-2u  spare", (unsigned int)i);
		}
	}
	shell_print(shell, "The log has the changes since:");
	for (uint32_t i = 0; i < region->log_count;) {
		i = print_log_sectors(shell, region, i);
	}
}

/* Prints the last records of a log sector, or all of them. */
static psa_status_t print_sector(const struct shell *shell, const cl_region *region, uint32_t log_sector, bool is_whole,
				 open_commit *open)
{
	uint32_t total;
	uint32_t first = 0;
	unsigned int number = (unsigned int)region->log[log_sector].number;
	psa_status_t status = count_records(log_sector, &total);

	if (status != PSA_SUCCESS) {
		return status;
	}
	if (!is_whole && total > LAST_RECORDS) {
		first = total - LAST_RECORDS;
		shell_print(shell, "Log sector #%u, its last %u of %u records (all: journal show %u):", number,
			    LAST_RECORDS, (unsigned int)total, number);
	} else {
		shell_print(shell, "Log sector #%u%s", number, total == 0U ? " has no records." : ":");
	}
	return print_records(shell, log_sector, first, open, &total);
}

/* Whether a log sector has records other than a stop. The start after a power cut numbers empty sectors too, on memory
 * that is written over in place. */
static psa_status_t has_records(uint32_t log_sector, bool *has_any)
{
	cl_log_record record;
	uint32_t count;
	psa_status_t status = cl_journal_read_records(log_sector, 0, &record, 1, &count);

	*has_any = count > 0U && record.type != CL_LOG_STOP;
	return status;
}

/* The newest log sector with records below a number, or NO_SECTOR. */
static psa_status_t find_older_sector(const cl_region *region, uint32_t number, uint32_t *found)
{
	*found = NO_SECTOR;
	for (uint32_t i = 0; i < region->log_count; i++) {
		uint32_t candidate = region->log[i].number;
		bool is_newer = *found == NO_SECTOR || candidate > region->log[*found].number;
		bool has_any = false;
		psa_status_t status = PSA_SUCCESS;

		if (candidate != 0U && candidate < number && is_newer) {
			status = has_records(i, &has_any);
		}
		if (status != PSA_SUCCESS) {
			return status;
		}
		if (has_any) {
			*found = i;
		}
	}
	return PSA_SUCCESS;
}

/* Whether a transaction goes on at the start of a log sector, perhaps behind a retry record. */
static psa_status_t continues_in(uint32_t log_sector, uint32_t commit, bool *does_continue)
{
	cl_log_record records[RECORDS_TO_CONTINUE];
	uint32_t count;
	psa_status_t status = cl_journal_read_records(log_sector, 0, records, ARRAY_SIZE(records), &count);

	*does_continue = false;
	for (uint32_t i = 0; i < count; i++) {
		*does_continue = *does_continue || records[i].commit == commit;
	}
	return status;
}

/* Prints the end of the log: its current sector, and the one with records before it. */
static psa_status_t print_newest_sectors(const struct shell *shell, const cl_region *region)
{
	open_commit open = {0};
	bool does_continue;
	uint32_t older;
	uint32_t current = current_log_sector(region);
	psa_status_t status;

	if (current == NO_SECTOR) {
		return PSA_SUCCESS;
	}
	status = find_older_sector(region, region->log[current].number, &older);
	if (status == PSA_SUCCESS && older != NO_SECTOR) {
		status = print_sector(shell, region, older, false, &open);
	}
	if (status == PSA_SUCCESS) {
		status = continues_in(current, open.commit, &does_continue);
	}
	if (status == PSA_SUCCESS) {
		if (!does_continue) {
			print_missing_commit(shell, &open);
		}
		status = print_sector(shell, region, current, false, &open);
	}
	if (status == PSA_SUCCESS) {
		print_missing_commit(shell, &open);
	}
	return status;
}

static int show_one(const struct shell *shell, const cl_region *region, uint32_t number)
{
	open_commit open = {0};
	uint32_t log_sector = number == 0U ? NO_SECTOR : next_log_sector(region, number - 1U);

	if (log_sector == NO_SECTOR || region->log[log_sector].number != number) {
		shell_error(shell, "No log sector has the number %u now.", (unsigned int)number);
		return -ENOENT;
	}
	return report(shell, print_sector(shell, region, log_sector, true, &open));
}

static int show_journal(const struct shell *shell, size_t argument_count, char **arguments)
{
	static cl_region region;
	uint32_t number;
	int result = report(shell, cl_journal_read_region(&region));

	if (result != 0) {
		return result;
	}
	if (argument_count < ONE_ARGUMENT) {
		print_region(shell, &region);
		return report(shell, print_newest_sectors(shell, &region));
	}
	return cl_shell_read_number(shell, arguments[1], &number) ? show_one(shell, &region, number) : -EINVAL;
}

/*
 * Watching.
 */

/* Prints which pages a checkpoint wrote, and which log sectors it freed. */
static void print_checkpoint(const struct shell *shell, const cl_region *before, const cl_region *now)
{
	bool has_run = false;

	for (uint32_t i = 0; i < now->base_count; i++) {
		const cl_base_sector *sector = &now->base[i];

		if (sector->has_page && (!before->base[i].has_page || before->base[i].version != sector->version)) {
			shell_print(shell, "  checkpoint: page %u is now in sector %u, with the commits up to %u",
				    (unsigned int)sector->page, (unsigned int)i, (unsigned int)sector->applied);
			has_run = true;
		}
	}
	for (uint32_t i = 0; i < now->log_count && has_run; i++) {
		if (before->log[i].state != CL_LOG_SECTOR_FREE && now->log[i].state == CL_LOG_SECTOR_FREE) {
			shell_print(shell, "  checkpoint: log sector #%u is free", (unsigned int)now->log[i].number);
		}
	}
}

/* Prints the records written since the last look, from where the current log sector ended then. */
static psa_status_t print_new_records(const struct shell *shell, const cl_region *now)
{
	open_commit open = {0};
	uint32_t old_current = current_log_sector(&watch.region);
	uint32_t old_number = old_current == NO_SECTOR ? 0U : watch.region.log[old_current].number;
	uint32_t first = watch.record_count;
	uint32_t start = old_number == 0U ? 0U : old_number - 1U;
	psa_status_t status = PSA_SUCCESS;

	for (uint32_t i = next_log_sector(now, start); i != NO_SECTOR && status == PSA_SUCCESS;
	     i = next_log_sector(now, now->log[i].number)) {
		if (now->log[i].number != old_number) {
			shell_print(shell, "  log sector #%u is opened", (unsigned int)now->log[i].number);
			first = 0;
		}
		status = print_records(shell, i, first, &open, &watch.record_count);
	}
	return status;
}

/* Called after each answer of the vault. The records are in the flash before the answer is given, and so they're
 * printed before what the command itself says. */
static void show_changes(void *context)
{
	const struct shell *shell = context;
	static cl_region now;
	psa_status_t status = cl_journal_read_region(&now);

	if (status == PSA_SUCCESS) {
		print_checkpoint(shell, &watch.region, &now);
		status = print_new_records(shell, &now);
		watch.region = now;
	}
	(void)report(shell, status);
}

static int start_watching(const struct shell *shell, cl_vault *vault)
{
	uint32_t current;
	psa_status_t status = cl_journal_read_region(&watch.region);

	if (status == PSA_SUCCESS) {
		current = current_log_sector(&watch.region);
		watch.record_count = 0;
		status = current == NO_SECTOR ? PSA_SUCCESS : count_records(current, &watch.record_count);
	}
	if (status == PSA_SUCCESS) {
		vault->on_answer = show_changes;
		/* The shell is never changed through this pointer. */
		vault->on_answer_context = (void *)(uintptr_t)shell;
		shell_print(shell, "After each call to the vault, the shell now shows the new records in the flash.");
	}
	return report(shell, status);
}

static int watch_journal(const struct shell *shell, size_t argument_count, char **arguments)
{
	cl_vault *vault = cl_shell_vault(shell);

	(void)argument_count;
	if (vault == NULL) {
		return -ENODEV;
	}
	if (strcmp(arguments[1], "on") == 0) {
		return start_watching(shell, vault);
	}
	if (strcmp(arguments[1], "off") == 0) {
		vault->on_answer = NULL;
		return 0;
	}
	shell_error(shell, "Say on or off.");
	return -EINVAL;
}

/*
 * The power cut.
 */

static int cut_power(const struct shell *shell, size_t argument_count, char **arguments)
{
	uint32_t place = 1;
	int result;

	if (argument_count >= ONE_ARGUMENT && !cl_shell_read_number(shell, arguments[1], &place)) {
		return -EINVAL;
	}
	if (place == 0U) {
		shell_error(shell, "Commits count from 1, the next one.");
		return -EINVAL;
	}
	result = report(shell, cl_journal_cut_commit(place));
	if (result == 0) {
		shell_print(shell, "The power will fail at commit %u from now, when half of its record is written.",
			    (unsigned int)place);
		shell_print(shell,
			    "Now have the vault store something, for example with vault backend_key or vault counter");
		shell_print(shell, "inc 0. The device then restarts, and journal show has what is left.");
		shell_print(shell, "This power cut is simulated. On a board, you can pull the cable instead.");
	}
	return result;
}

SHELL_STATIC_SUBCMD_SET_CREATE(JOURNAL_COMMANDS,
			       SHELL_CMD_ARG(show, NULL, "[log sector's number]: the pages, and the log's last records",
					     show_journal, 1, 1),
			       SHELL_CMD_ARG(watch, NULL, "<on | off>: show what each call to the vault stores",
					     watch_journal, ONE_ARGUMENT, 0),
			       SHELL_CMD_ARG(cut, NULL,
					     "[n]: cut the power in the middle of the next commit, or of the n-th",
					     cut_power, 1, 1),
			       SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(journal, &JOURNAL_COMMANDS, "How the vault's data is stored, but never the data itself", NULL);
