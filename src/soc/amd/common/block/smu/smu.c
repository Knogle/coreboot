/* SPDX-License-Identifier: GPL-2.0-only */

#include <timer.h>
#include <cpu/cpu.h>
#include <console/console.h>
#include <amdblocks/smn.h>
#include <amdblocks/smu.h>
#include <soc/smu.h>
#include <thread.h>
#include <types.h>
#include <cpu/x86/tsc.h>

/* Optional board-owned persistence; never prints or changes mailbox state. */
void __weak mainboard_smu_poll_snapshot(uint32_t tagged_polls, uint32_t tsc_ms,
				      uint32_t monotonic_ms)
{
}

/* returns SMU_MESG_RESP_OK, SMU_MESG_RESP_TIMEOUT or a negative number */
static int32_t smu_poll_response(bool print_command_duration, bool dxio_critical, bool quiet,
			       bool trace_poll)
{
	struct stopwatch sw;
	const long timeout_ms = 10 * MSECS_PER_SEC;
	const unsigned int poll_limit = 1U << 20;
	const unsigned long mhz = trace_poll ? tsc_freq_mhz() : 0;
	const uint64_t start_ticks = trace_poll ? rdtscll() : 0;
	unsigned int polls = 0;
	int32_t result;

	stopwatch_init_msecs_expire(&sw, timeout_ms);

	while (1) {
		result = smn_read32(SMN_SMU_MESG_RESP);
		polls++;
		const bool monotonic_expired = stopwatch_expired(&sw);
		uint64_t elapsed_ms = 0;
		if (trace_poll && mhz)
			elapsed_ms = (rdtscll() - start_ticks) / mhz / 1000;
		const bool raw_expired = trace_poll && mhz && elapsed_ms >= timeout_ms;
		const bool exhausted = trace_poll && polls >= poll_limit;
		/* Persist only after polling exits; no CMOS/POST I/O in the active loop. */
		if (trace_poll && (result || raw_expired || monotonic_expired || exhausted)) {
			const int64_t mono_ms = stopwatch_duration_usecs(&sw) / 1000;
			/* Reason: sample=0, response=1, raw-TSC=2, monotonic=3, budget=4. */
			const uint32_t reason = result ? 1 : raw_expired ? 2 :
				monotonic_expired ? 3 : exhausted ? 4 : 0;
			mainboard_smu_poll_snapshot((reason << 24) | polls,
				elapsed_ms > UINT32_MAX ? UINT32_MAX : elapsed_ms,
				mono_ms < 0 || mono_ms > UINT32_MAX ? UINT32_MAX : mono_ms);
		}
		if (result)
			break;

		if (monotonic_expired || raw_expired || exhausted) {
			if (quiet)
				return SMU_MESG_RESP_TIMEOUT;
			printk(BIOS_ERR, "SMU timeout: resp=%08x msgid=%08x\n",
			       smn_read32(SMN_SMU_MESG_RESP),
			       smn_read32(SMN_SMU_MESG_ID));
			for (size_t i = 0; i < SMU_NUM_ARGS; i++)
				printk(BIOS_ERR, "SMU arg%zu=%08x\n", i,
				       smn_read32(SMN_SMU_MESG_ARG(i)));
			return SMU_MESG_RESP_TIMEOUT;
		}
		/* Keep early Vermeer DXIO reconfiguration on the calling CPU. */
		if (dxio_critical)
			cpu_relax();
		else
			thread_yield();
	}

	if (print_command_duration && !quiet)
		printk(BIOS_SPEW, "SMU command consumed %lld usecs\n",
		       stopwatch_duration_usecs(&sw));
	return result;
}

/*
 * Send a message and bi-directional payload to the SMU. SMU response, if any, is returned via
 * *arg.
 */
static int32_t send_smu_message_raw_internal(enum smu_message_id message_id,
					     struct smu_payload *arg, bool quiet)
{
	int32_t response;
	size_t i;
	/* Do not schedule unrelated work during early PCIe topology changes. */
	const bool dxio_critical = CONFIG(SOC_AMD_VERMEER) && (uint32_t)message_id == 8;
	const bool trace = dxio_critical && arg->msg[0] == 0x308;

	if (trace) {
		post_code(0xe0);
		if (!quiet)
			printk(BIOS_INFO, "Vermeer ACK: wait for ready\n");
	}

	/* Wait until the SMU can process a new request; an old failed response is harmless. */
	if (smu_poll_response(false, dxio_critical, quiet, false) == SMU_MESG_RESP_TIMEOUT)
		return SMU_MESG_RESP_TIMEOUT;

	if (trace) {
		post_code(0xe1);
		if (!quiet)
			printk(BIOS_INFO, "Vermeer ACK: clearing response\n");
	}
	/* Clear response register */
	smn_write32(SMN_SMU_MESG_RESP, 0);

	if (trace) {
		post_code(0xe2);
		if (!quiet)
			printk(BIOS_INFO, "Vermeer ACK: writing arguments\n");
	}
	/* Populate arguments */
	for (i = 0; i < SMU_NUM_ARGS; i++)
		smn_write32(SMN_SMU_MESG_ARG(i), arg->msg[i]);

	if (trace) {
		post_code(0xe3);
		if (!quiet)
			printk(BIOS_INFO, "Vermeer ACK: ringing doorbell\n");
	}
	/* Send message to SMU */
	if (trace && quiet)
		mainboard_smu_poll_snapshot(6U << 24, 0, 0); /* Armed before doorbell. */
	smn_write32(SMN_SMU_MESG_ID, message_id);

	if (trace) {
		if (!quiet)
			post_code(0xe4);
		if (!quiet)
			printk(BIOS_INFO, "Vermeer ACK: doorbell written; polling response\n");
	}
	/* Wait until the SMU has processed the message */
	response = smu_poll_response(true, dxio_critical, quiet, trace && quiet);
	if (response == SMU_MESG_RESP_TIMEOUT)
		return SMU_MESG_RESP_TIMEOUT;

	if (trace) {
		post_code(0xe5);
		if (!quiet)
			printk(BIOS_INFO, "Vermeer ACK: response %08x; reading arguments\n", response);
	}
	/* Copy returned values, even when the response isn't SMU_MESG_RESP_OK */
	for (i = 0; i < SMU_NUM_ARGS; i++)
		arg->msg[i] = smn_read32(SMN_SMU_MESG_ARG(i));

	if (trace) {
		post_code(0xe6);
		if (!quiet)
			printk(BIOS_INFO, "Vermeer ACK: transaction returned\n");
	}
	return response;
}

int32_t send_smu_message_raw(enum smu_message_id message_id, struct smu_payload *arg)
{
	return send_smu_message_raw_internal(message_id, arg, false);
}

int32_t send_smu_message_raw_quiet(enum smu_message_id message_id, struct smu_payload *arg)
{
	return send_smu_message_raw_internal(message_id, arg, true);
}

enum cb_err send_smu_message(enum smu_message_id message_id, struct smu_payload *arg)
{
	struct smu_payload response = *arg;

	if (send_smu_message_raw(message_id, &response) != SMU_MESG_RESP_OK)
		return CB_ERR;

	*arg = response;
	return CB_SUCCESS;
}
