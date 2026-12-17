/* SPDX-License-Identifier: GPL-2.0-only */

#include <amdblocks/smn.h>
#include <amdblocks/smu.h>
#include <arch/cache.h>
#include <arch/io.h>
#include <bootstate.h>
#include <console/console.h>
#include <console/uart.h>
#include <cpu/cpu.h>
#include <cpu/x86/tsc.h>
#include <delay.h>
#include <stdio.h>
#include <device/device.h>
#include <device/mmio.h>
#include <device/pci.h>
#include <device/pci_ops.h>
#include <soc/pci_windows.h>
#include <soc/smu.h>
#include <stddef.h>
#include <string.h>
#include <timer.h>

/* Keep serial I/O out of the state-8 transition until event servicing finishes. */
static bool quiet_uart;
static bool shared_reset_started;
static bool early_bus_active;
static bool dxio_initialized;
static uint32_t early_bus_original;
#define dxio_printk(level, ...) do { if (!quiet_uart) printk(level, __VA_ARGS__); } while (0)

/*
 * Events are invisible while serial output is suppressed after state 8, but the
 * post-vetting events are exactly what decides whether the links train. Record
 * them in RAM and replay the history once serial output is restored.
 */
#define DXIO_EVENT_HISTORY 40
static struct dxio_event_record {
	uint8_t kind;
	uint8_t reserved;
	uint16_t state;
	uint32_t arg;
} event_history[DXIO_EVENT_HISTORY];
static size_t event_history_count;

static void record_event(uint8_t kind, uint16_t state, uint32_t arg)
{
	if (event_history_count < DXIO_EVENT_HISTORY)
		event_history[event_history_count++] =
			(struct dxio_event_record){ .kind = kind, .state = state, .arg = arg };
}

static void dump_event_history(void)
{
	for (size_t i = 0; i < event_history_count; i++)
		dxio_printk(BIOS_INFO, "Vermeer DXIO: event %zu kind %u state %u arg %08x\n",
			   i, event_history[i].kind, event_history[i].state,
			   event_history[i].arg);
}

/* Snapshot only at host-service boundaries, never inside a mailbox poll.
 * Fixed banks were validated by the LC-history hardware image. No UART,
 * POST/CMOS, SMU request, delay or register-data write occurs while capturing.
 */
#define DXIO_TRAINING_SNAPSHOTS 8
static struct dxio_training_snapshot {
	uint64_t tsc;
	uint32_t kind, state, arg, gpio26;
	uint8_t gpio116;
	struct { uint32_t control, speed, history[6]; } port[3];
} training_snapshots[DXIO_TRAINING_SNAPSHOTS];
static size_t training_snapshot_count;
static const uint32_t training_bases[] = {0x11840000, 0x11441000, 0x11440000};

static void capture_training_snapshot(uint32_t kind, uint32_t state, uint32_t arg)
{
	if (training_snapshot_count == ARRAY_SIZE(training_snapshots))
		return;
	struct dxio_training_snapshot *snapshot = &training_snapshots[training_snapshot_count++];
	snapshot->tsc = rdtscll();
	snapshot->kind = kind;
	snapshot->state = state;
	snapshot->arg = arg;
	snapshot->gpio26 = read32p(0xfed81568);
	snapshot->gpio116 = read8p(0xfed816d2);
	for (size_t i = 0; i < ARRAY_SIZE(training_bases); i++) {
		const uint32_t base = training_bases[i];
		snapshot->port[i].control = smn_read32(base + 0x80);
		snapshot->port[i].speed = smn_read32(base + 0x290);
		for (size_t n = 0; n < ARRAY_SIZE(snapshot->port[i].history); n++)
			snapshot->port[i].history[n] = smn_read32(base + 0x294 + n * 4);
	}
}

static void dump_training_snapshots(void)
{
	for (size_t i = 0; i < training_snapshot_count; i++) {
		const struct dxio_training_snapshot *snapshot = &training_snapshots[i];
		dxio_printk(BIOS_INFO, "Vermeer DXIO checkpoint %zu TSC %016llx kind %u state %u arg %u GPIO26 %08x GPIO116 %02x\n",
			   i, (unsigned long long)snapshot->tsc, snapshot->kind, snapshot->state,
			   snapshot->arg, snapshot->gpio26, snapshot->gpio116);
		for (size_t n = 0; n < ARRAY_SIZE(training_bases); n++) {
			const uint32_t *history = snapshot->port[n].history;
			dxio_printk(BIOS_INFO, "Vermeer DXIO checkpoint port %08x control %08x speed %08x LC %08x %08x %08x %08x %08x %08x\n",
				   training_bases[n], snapshot->port[n].control, snapshot->port[n].speed,
				   history[0], history[1], history[2], history[3], history[4], history[5]);
		}
	}
}

/*
 * Legacy DXIO 3.1 wire format recovered from 1.J5 AmdNbioPciePei, not the newer
 * openSIL MPIO format. Engine stride is 40 bytes, platform header is 16 bytes.
 * The vendor builder allocates an additional 8 zero bytes after the engines.
 */
struct dxio_engine {
	uint8_t type;
	uint8_t hotplug;
	uint8_t start_lane;
	uint8_t end_lane;
	uint8_t reset_id;
	uint8_t gpio_group;
	uint16_t flags;
	uint32_t reserved0;
	uint32_t devfn;
	uint32_t link;
	uint32_t misc;
	uint32_t mac;
	uint32_t training;
	uint32_t reserved1;
	uint32_t reserved2;
} __packed;

/* x16 slot as one port, or split (x8x8, x8x4x4, x4x4x4x4; the last from the
   B565D4-V1L port): indices 0..2 keep their meaning, 3..5 are the extra ports.
   The count is chosen at run time by vermeer_pcie_slot_mode(). */
#define DXIO_SATA_ENGINES (CONFIG(MS7C02_M2_SATA) ? 2 : 0)
#define DXIO_MAX_ENGINES (6 + DXIO_SATA_ENGINES)

/* PCIe indices stay stable. SATA descriptors follow the last PCIe engine. */
static unsigned int dxio_engines = 3;

struct dxio_platform {
	uint16_t type;
	uint16_t reserved0;
	uint32_t reserved1;
	uint32_t reserved2;
	uint16_t engines;
	uint16_t reserved3;
	struct dxio_engine engine[DXIO_MAX_ENGINES];
	uint32_t padding[2];
} __packed;

_Static_assert(sizeof(struct dxio_engine) == 40, "DXIO engine wire size");
_Static_assert(offsetof(struct dxio_engine, devfn) == 12, "DXIO BDF field");
_Static_assert(offsetof(struct dxio_engine, link) == 16, "DXIO link field");
_Static_assert(offsetof(struct dxio_engine, mac) == 24, "DXIO MAC field");
_Static_assert(offsetof(struct dxio_platform, engine) == 16, "DXIO platform header");
_Static_assert(sizeof(struct dxio_platform) == 24 + 40 * DXIO_MAX_ENGINES, "DXIO platform wire size");

static unsigned int dxio_engine_count(void)
{
	return dxio_engines + DXIO_SATA_ENGINES;
}

/* Wire size for the engines in use. The unused engines behind them are zero and
   supply the eight-byte zero tail. */
static size_t dxio_platform_size(void)
{
	return 24 + sizeof(struct dxio_engine) * dxio_engine_count();
}

/* 0: x16, 1: x8x8, 2: x8x4x4, 3: x4x4x4x4. The mainboard may read a setup option. */
__weak unsigned int vermeer_pcie_slot_mode(void)
{
	return CONFIG(VERMEER_PCIE_FOUR_X4) ? 3 : 0;
}


/*
 * The SMU stalled reading the former high-CBMEM address 0xbf6c7380. Keep the DMA
 * buffer near the vendor's PEI allocations, in a dedicated early-reserved region.
 * memlayout_x86.ld reserves this page and checks overlap with APOB/caches/bootblock.
 */
_Static_assert(sizeof(struct dxio_platform) <= 0x1000, "DXIO DMA buffer overflow");
_Static_assert((CONFIG_VERMEER_DXIO_DMA_BASE & 63) == 0, "DXIO DMA alignment");
static struct dxio_platform *const platform =
	(void *)(uintptr_t)CONFIG_VERMEER_DXIO_DMA_BASE;

/* RAM-only transport trace: do not print or access SMN inside a transaction. */
#define DXIO_REQUEST_HISTORY 128
static struct dxio_request_record {
	uint64_t start, end;
	uint32_t input[6], output[6];
	int32_t status;
	bool quiet;
} request_history[DXIO_REQUEST_HISTORY];
static size_t request_history_count;
static unsigned int request_history_dropped;

static void dump_request_history(void)
{
	dxio_printk(BIOS_INFO, "Vermeer DXIO transport records %zu dropped %u TSC MHz %lu\n",
		   request_history_count, request_history_dropped, tsc_freq_mhz());
	for (size_t i = 0; i < request_history_count; i++) {
		const struct dxio_request_record *r = &request_history[i];
		dxio_printk(BIOS_INFO, "Vermeer DXIO transport %zu quiet %u TSC %016llx end %016llx status %08x\n",
			   i, r->quiet, (unsigned long long)r->start,
			   (unsigned long long)r->end, r->status);
		dxio_printk(BIOS_INFO, "Vermeer DXIO transport input %08x %08x %08x %08x %08x %08x\n",
			   r->input[0], r->input[1], r->input[2], r->input[3], r->input[4], r->input[5]);
		dxio_printk(BIOS_INFO, "Vermeer DXIO transport output %08x %08x %08x %08x %08x %08x\n",
			   r->output[0], r->output[1], r->output[2], r->output[3], r->output[4], r->output[5]);
	}
}

/* Stock 09e4e7cf walks four-dword entry headers using entry byte size.
 * Diagnose the runtime ABL output; never follow pointers from its payload.
 */
static void dump_runtime_apob(const void *buffer, size_t capacity)
{
	const uint8_t *data = buffer;
	uint32_t header[4];
	if (capacity < sizeof(header))
		return;
	memcpy(header, data, sizeof(header));
	dxio_printk(BIOS_INFO, "Vermeer APOB signature %08x version %u size %08x first %08x capacity %zx\n",
		   header[0], header[1], header[2], header[3], capacity);
	if (CONFIG(VERMEER_APOB_FULL_DUMP) && header[0] == 0x424f5041 && header[2] <= capacity) {
		/* Raw APOB for the stock-PEI emulator (tools/emu_stock_pei.py). */
		for (uint32_t off = 0; off < header[2]; off += 32) {
			printk(BIOS_INFO, "APOBDUMP %05x:", off);
			for (uint32_t i = 0; i < 32 && off + i < header[2]; i++)
				printk(BIOS_INFO, "%02x", data[off + i]);
			printk(BIOS_INFO, "\n");
		}
	}
	if (header[0] != 0x424f5041 || header[1] != 24 ||
	    header[2] > capacity || header[2] < sizeof(header) ||
	    header[3] < sizeof(header) || header[3] > header[2]) {
		dxio_printk(BIOS_ERR, "Vermeer APOB unsupported or invalid header; no entry reads\n");
		return;
	}
	uint32_t offset = header[3];
	unsigned int entries = 0, phy_entries = 0;
	while (offset < header[2] && entries < 64) {
		uint32_t entry[4];
		if (header[2] - offset < sizeof(entry)) {
			dxio_printk(BIOS_ERR, "Vermeer APOB truncated entry at %08x\n", offset);
			return;
		}
		memcpy(entry, data + offset, sizeof(entry));
		if (entry[3] < sizeof(entry) || entry[3] > header[2] - offset) {
			dxio_printk(BIOS_ERR, "Vermeer APOB invalid entry length at %08x size %08x\n",
				   offset, entry[3]);
			return;
		}
		dxio_printk(BIOS_INFO, "Vermeer APOB entry %u +%08x group %08x type %08x instance %08x size %08x\n",
			   entries, offset, entry[0], entry[1], entry[2], entry[3]);
		/* Stock requests exact group9/type21/instance0. Log high-bit variants
		 * separately as raw data; do not assume they are active entries.
		 */
		if ((entry[0] & 0xffff) == 9 && (entry[1] & 0xffff) == 21) {
			phy_entries++;
			const size_t length = entry[3] < 0x134 ? entry[3] : 0x134;
			for (size_t n = 0; n < length; n += 16) {
				uint32_t words[4] = {0};
				const size_t count = length - n < 16 ? length - n : 16;
				memcpy(words, data + offset + n, count);
				dxio_printk(BIOS_INFO, "Vermeer APOB PHY raw +%08x %08x %08x %08x %08x\n",
					   offset + (uint32_t)n, words[0], words[1], words[2], words[3]);
			}
		}
		offset += entry[3];
		entries++;
	}
	dxio_printk(BIOS_INFO, "Vermeer APOB entries %u PHY candidates %u complete %u\n",
		   entries, phy_entries, offset == header[2]);
}

static bool dxio_request(uint32_t command, uint32_t a1, uint32_t a2, uint32_t a3,
		    uint32_t a4, uint32_t a5, struct smu_payload *result)
{
	struct smu_payload payload = { .msg = { command, a1, a2, a3, a4, a5 } };
	dxio_printk(BIOS_INFO, "Vermeer DXIO: sending %03x\n", command);
	struct dxio_request_record *trace = NULL;
	if (request_history_count < ARRAY_SIZE(request_history)) {
		trace = &request_history[request_history_count++];
		memcpy(trace->input, payload.msg, sizeof(trace->input));
		trace->quiet = quiet_uart;
		trace->start = rdtscll();
	} else {
		request_history_dropped++;
	}
	const int32_t status = quiet_uart ?
		send_smu_message_raw_quiet(SMC_MSG_DXIO_SERVICE, &payload) :
		send_smu_message_raw(SMC_MSG_DXIO_SERVICE, &payload);
	if (trace) {
		trace->end = rdtscll();
		trace->status = status;
		memcpy(trace->output, payload.msg, sizeof(trace->output));
	}
	dxio_printk(BIOS_INFO, "Vermeer DXIO: request %03x SMU %08x args "
	       "%08x %08x %08x %08x %08x %08x\n", command, status,
	       payload.msg[0], payload.msg[1], payload.msg[2], payload.msg[3],
	       payload.msg[4], payload.msg[5]);
	if (result)
		*result = payload;
	return status == SMU_MESG_RESP_OK;
}

static bool command(uint32_t cmd, uint32_t a1, uint32_t a2, uint32_t a3,
		    uint32_t a4, uint32_t a5)
{
	struct smu_payload result;
	if (!dxio_request(cmd, a1, a2, a3, a4, a5, &result))
		return false;
	/* Vendor DxioLibServiceRequest also normalizes the 0x3xx status form. */
	return result.msg[0] == 3 || (result.msg[0] & 0xffffff00) == 0x300;
}

/*
 * Stock 09e4d687 passes the descriptor index in mapper context byte 2;
 * 09e4d31b copies it to host-engine byte 0x22's low nibble. PcieSetSpeed
 * 09e44c3f uses that nibble for request 0x810, not the MAC port ID/BDF.
 * The early chipset fixup changes its devfn to 0x200, so callers identify
 * the chipset by lanes and the endpoints by their descriptor index.
 */
bool vermeer_dxio_set_engine_speed(unsigned int index, unsigned int speed)
{
	/*
	 * Gen4 is only ever requested for the CPU-attached endpoints (GPU index 0,
	 * NVMe index 1). The chipset/Promontory engine stays at Gen3.
	 */
	if (!dxio_initialized || speed < 1 || speed > (index != 2 ? 4 : 3) ||
	    platform->engines != dxio_engine_count() ||
	    index >= dxio_engines)
		return false;
	const struct dxio_engine *engine = &platform->engine[index];
	if (engine->type != 1 || ((engine->training >> 8) & 0xff) != 14)
		return false;
	dxio_printk(BIOS_INFO,
		    "Vermeer DXIO speed: engine %u lanes %u-%u target Gen%u\n",
		    index, engine->start_lane, engine->end_lane, speed);
	return command(0x810, 1, speed, index, 0, 0);
}

bool vermeer_dxio_set_chipset_speed(unsigned int speed)
{
	if (!dxio_initialized || speed < 1 || speed > 3 ||
	    platform->engines != dxio_engine_count())
		return false;
	for (size_t i = 0; i < dxio_engines; i++) {
		const struct dxio_engine *engine = &platform->engine[i];
		if (engine->type != 1 || engine->start_lane != 8 || engine->end_lane != 11 ||
		    (engine->link & 3) != 3)
			continue;
		return vermeer_dxio_set_engine_speed(i, speed);
	}
	return false;
}

static void build_platform(void)
{
	/*
	 * 1.J5 Vermeer OEM $A26 table, with its single-x16 and PCIe-M.2 settings:
	 * graphics 16..31, M.2 0..7 (maximum width; the device may negotiate x4),
	 * Promontory 8..11. PCIe-M.2 mode leaves the shared SATA lanes unused.
	 * GPIO groups and requested BDFs come from the same OEM records.
	 * Split modes follow the B565D4-V1L order: 03.1 takes the highest lanes.
	 */
	struct port {
		uint8_t first, last, group, devfn;
	};
	static const struct port fixed[] = {
		{  0, CONFIG(MS7C02_M2_SATA) ? 1 : 7, 7, PCI_DEVFN(1, 1) },
		{  8, 11, 3, PCI_DEVFN(1, 3) },
	};
	static const struct port slot[4][4] = {
		{ { 16, 31, 2, PCI_DEVFN(3, 1) } },
		{ { 24, 31, 2, PCI_DEVFN(3, 1) }, { 16, 23, 2, PCI_DEVFN(3, 2) } },
		{ { 24, 31, 2, PCI_DEVFN(3, 1) }, { 20, 23, 2, PCI_DEVFN(3, 2) },
		  { 16, 19, 2, PCI_DEVFN(3, 3) } },
		{ { 28, 31, 2, PCI_DEVFN(3, 1) }, { 24, 27, 2, PCI_DEVFN(3, 2) },
		  { 20, 23, 2, PCI_DEVFN(3, 3) }, { 16, 19, 2, PCI_DEVFN(3, 4) } },
	};
	static const char *const mode_name[] = { "x16", "x8x8", "x8x4x4", "x4x4x4x4" };
	unsigned int mode = vermeer_pcie_slot_mode();
	if (mode > 3)
		mode = 0;
	struct port ports[DXIO_MAX_ENGINES];
	ports[0] = slot[mode][0];
	ports[1] = fixed[0];
	ports[2] = fixed[1];
	dxio_engines = 3;
	for (size_t i = 1; i < 4 && slot[mode][i].last; i++)
		ports[dxio_engines++] = slot[mode][i];

	memset(platform, 0, sizeof(*platform));
	platform->engines = dxio_engine_count();
	dxio_printk(BIOS_INFO, "Vermeer DXIO: graphics slot %s, %u engines\n",
		    mode_name[mode], platform->engines);
	for (size_t i = 0; i < dxio_engines; i++) {
		struct dxio_engine *engine = &platform->engine[i];
		engine->type = 1;
		engine->reset_id = 1;
		engine->start_lane = ports[i].first;
		engine->end_lane = ports[i].last;
		engine->gpio_group = ports[i].group;
		engine->devfn = ports[i].devfn;
		/* Stock builder format after topology workarounds, PSPP/ForceReset off. */
		engine->link = BIT(19) | BIT(20) | BIT(0);
		if (i == 2)
			engine->link |= BIT(1) | (1 << 4); /* Chipset early training starts at Gen1. */
		else {
			/* The descriptor link word: bit 0 = port present, bit 1 = link
			 * kind flag from the OEM record (stock sets it only on the
			 * chipset/Promontory port), bits 4:7 = max link speed (stock's
			 * builder logs it as "maxLinkSpeedCap" and its "Forcing Gen1/Gen3"
			 * paths write 0x10 and 0x30 there).
			 *
			 * Bits 0:3 stay as the OEM record has them. Setting bit 1 on these
			 * slots makes the SMU treat them as SB links and it wedges at DXIO
			 * state 8 (2026-11-02 03:09 and 03:31 boots).
			 */
			engine->link |= (uint32_t)(i == 0 || i > 2 ? CONFIG_VERMEER_PCIE_GPU_MAX_SPEED :
						   CONFIG_VERMEER_PCIE_MAX_SPEED) << 4;
			engine->misc = 0;
		}
		if (CONFIG(VERMEER_PCIE_STOCK_DESCRIPTOR)) {
			/* Executed stock builder with real PCDs: speed Auto, misc 7 on all
			   PCIe engines; the chipset keeps its early-training Gen1 start. */
			if (i != 2)
				engine->link &= ~0xf0U;
			engine->misc = 7;
		}
		if (CONFIG(VERMEER_PCIE_GEN4_START) && i != 2) {
			/* Stock straps/misc, but ask for Gen4 in bits 4:7. */
			engine->link = (engine->link & ~0xf0U) | (4U << 4);
			if (CONFIG(VERMEER_PCIE_GEN4_MISC4))
				engine->misc = 4;
			printk(BIOS_NOTICE,
			       "Gen4 donor experiment: CPU engine %zu link %08x misc %08x\n",
			       i, engine->link, engine->misc);
		}
		dxio_printk(BIOS_INFO, "Vermeer DXIO: engine %zu lanes %u-%u devfn %02x reset %u\n",
		       i, engine->start_lane, engine->end_lane, ports[i].devfn,
		       engine->gpio_group);
	}

	/* MS-7C02 H.40 $A26 uses two independent long-channel SATA links. */
	for (size_t i = dxio_engines; i < platform->engines; i++) {
		struct dxio_engine *engine = &platform->engine[i];

		engine->type = 3;
		engine->reset_id = 1;
		engine->gpio_group = 9;
		engine->start_lane = 4 + i - dxio_engines;
		engine->end_lane = engine->start_lane;
		engine->misc = 2 << 4; /* Long channel */
	}
}

static bool set_gpu_reset(uint32_t deassert)
{
	/* Stock SetGpio (09f1778a) writes this byte, not the entire GPIO dword. */
	const uintptr_t control = 0xfed816d2;
	const uint8_t before = read8p(control);
	if (before == UINT8_MAX)
		return false;
	const uint8_t expected = (before & 0xbf) | (deassert ? 0xc0 : 0x80);
	write8p(control, expected);
	const uint8_t after = read8p(control);
	dxio_printk(BIOS_INFO, "Vermeer CPM action: GPIO116 %s byte %02x expected %02x\n",
		   deassert ? "deasserted" : "asserted", after, expected);
	return (after & 0xc0) == (expected & 0xc0);
}

/* Replay this board's complete stock $A10 table before DXIO. GPIO116 is
 * CLK_REQ2_M.2 on the schematic, not a dedicated GPU PERST. Direction/value
 * changes for it belong to the firmware-requested $A15 actions below.
 */
static bool initialize_board_pads(void)
{
	static const struct { uint16_t pin, attributes; } pads[] = {
		{2, 0x0882}, {5, 0x0882}, {9, 0x08a1}, {17, 0x0888},
		{18, 0x0888}, {264, 0x09a2}, {22, 0x0a82}, {265, 0x09a2},
		{40, 0x08a2}, {143, 0x0980}, {76, 0x08a2}, {89, 0x0882},
		{91, 0x0888}, {136, 0x0980}, {135, 0x0a80}, {141, 0x09c0},
		{140, 0x0ac2}, {138, 0x09c2}, {137, 0x0ac2}, {115, 0x08ac},
		{116, 0x08a8}, {118, 0x08a8}, {129, 0x08a8}, {130, 0x0888},
		{132, 0x08ac},
	};
	for (size_t i = 0; i < ARRAY_SIZE(pads); i++) {
		const unsigned int pin = pads[i].pin, attr = pads[i].attributes;
		const uintptr_t control = (pin < 256 ? 0xfed81502 : 0xfed81202)
			+ (pin & 255) * 4;
		const uintptr_t mux_addr = (pin < 256 ? 0xfed80d00 : 0xfed812c0)
			+ (pin & 255);
		const uint8_t before = read8p(control), old_mux = read8p(mux_addr);
		if (before == UINT8_MAX || old_mux == UINT8_MAX)
			return false;
		uint8_t value = before;
		/* Stock CPM SetGpio, header revision 5, at 09f1778a. */
		if (attr & 0x80)
			value = (value & 0xc7) | ((attr & 4) ? 8 : 0)
				| ((attr & 0x20) ? 0x10 : 0) | ((attr & 0x40) ? 0x20 : 0);
		if (!(attr & 8)) {
			if (attr & 2)
				value &= 0x7f;
			else if (attr & 1)
				value |= 0xc0;
			else
				value = (value & 0xbf) | 0x80;
		}
		write8p(control, value);
		if (attr & 0x800)
			write8p(mux_addr, (attr >> 8) & 7);
		const uint8_t after = read8p(control), new_mux = read8p(mux_addr);
		dxio_printk(BIOS_INFO, "Vermeer CPM pad %u attr %04x control %02x -> %02x mux %02x -> %02x\n",
			   pin, attr, before, after, old_mux, new_mux);
		if ((after & 0xf8) != (value & 0xf8) ||
		    ((attr & 0x800) && new_mux != ((attr >> 8) & 7)))
			return false;
	}
	return true;
}

/* Omitted stock NBIO base-table wrapper policy, executed before DXIO.
 * PCD booleans 25a and 10 both have stored default 1. These are the selected
 * eight writes observed while executing stock table 09e1ddf0, not guessed PHY
 * lane values. Other base-table writes remain outside this experiment.
 */
static bool configure_wrapper_base_policy(void)
{
	uint32_t values[2][2];
	for (unsigned int wrapper = 0; wrapper < 2; wrapper++) {
		const uint32_t base = 0x11180000 + VERMEER_NBIO_SMN_OFFSET + (wrapper << 22);
		for (unsigned int slot = 0; slot < 2; slot++) {
			values[wrapper][slot] = smn_read32(base + 0x70 + slot * 4);
			if (values[wrapper][slot] == UINT32_MAX)
				return false;
		}
	}
	/* Match stock record order: first policy on both wrappers, then second. */
	static const uint32_t clear[2][2] = {
		{0xe0000000, 0x80000000}, {0x00d00000, 0x00800000},
	};
	static const uint32_t set[2][2] = {
		{0xe0000000, 0x00004000}, {0x00d00000, 0x00002000},
	};
	for (unsigned int policy = 0; policy < 2; policy++) {
		for (unsigned int wrapper = 0; wrapper < 2; wrapper++) {
			const uint32_t base = 0x11180000 + VERMEER_NBIO_SMN_OFFSET + (wrapper << 22);
			for (unsigned int slot = 0; slot < 2; slot++) {
				const uint32_t reg = base + 0x70 + slot * 4;
				const uint32_t before = values[wrapper][slot];
				const uint32_t expected = (before & ~clear[policy][slot]) | set[policy][slot];
				smn_write32(reg, expected);
				const uint32_t after = smn_read32(reg);
				dxio_printk(BIOS_INFO, "Vermeer wrapper base [%08x] %08x -> %08x expected %08x\n",
					   reg, before, after, expected);
				if (after != expected)
					return false;
				values[wrapper][slot] = after;
			}
		}
	}
	return true;
}

static bool shared_reset(uint32_t group, uint32_t deassert)
{
	/* No PCIe PERST action for the SATA group in the H.40 $A15 table. */
	if (CONFIG(MS7C02_M2_SATA) && group == 9)
		return deassert <= 1;

	if ((group != 1 && group != 2 && group != 3 && group != 7 && group != 0 && group != 0x80) ||
	    deassert > 1) {
		dxio_printk(BIOS_ERR, "Vermeer DXIO: unsupported reset group %u action %u\n",
		       group, deassert);
		return false;
	}
	/*
	 * Shared AM4 PERST sequence from the vendor's reset callback (09e4ebf1).
	 * GPIO26 is shared PCIE_RST_L. The separate $A15 CPM action for groups
	 * 1/2 and the 80 deassert alias controls GPIO116 after this shared sequence.
	 */
	const uintptr_t mux = 0xfed80d1a;
	const uintptr_t gpio = 0xfed81568;
	const uint8_t saved_mux = read8p(mux);
	const uint32_t original = read32p(gpio);
	if (original == UINT32_MAX || saved_mux == UINT8_MAX)
		return false;
	write8p(mux, 1);
	/* Stock PCD2e8 starts false. The first callback forces assertion even
	 * when DXIO only requests deassert (the observed hardware event stream).
	 */
	if (!shared_reset_started) {
		const uint32_t asserted = (original & 0xff8fffff) | 0x00800000;
		write32p(gpio, asserted);
		const uint32_t after = read32p(gpio);
		dxio_printk(BIOS_INFO, "Vermeer PERST initial assertion: %08x -> %08x expected %08x\n",
			   original, after, asserted);
		if ((after & 0x00c00000) != 0x00800000) {
			write8p(mux, 0);
			return false;
		}
		mdelay(10);
		shared_reset_started = true;
	}
	write32p(gpio, (original & ~0x00700000) | (deassert ? 0x00c00000 : 0x00800000));
	const uint32_t after = read32p(gpio);
	const uint32_t expected_control = deassert ? 0x00c00000 : 0x00800000;
	dxio_printk(BIOS_INFO, "Vermeer PERST requested action: GPIO26 %08x expected control %08x\n",
		   after, expected_control);
	/* Stock restores mux zero before the delegated CPM action. */
	write8p(mux, 0);
	if ((after & 0x00c00000) != expected_control)
		return false;
	mdelay(deassert ? 100 : 10);
	if ((group == 1 || group == 2 || ((group == 0 || group == 0x80) && deassert)) &&
	    !set_gpu_reset(deassert))
		return false;
	dxio_printk(BIOS_INFO, "Vermeer DXIO: shared PERST group %u %s\n", group,
	       deassert ? "deasserted" : "asserted");
	return true;
}

static bool fetch_platform(void)
{
	wbinvd();
	if (!command(0x14, 0, (uintptr_t)platform, dxio_platform_size() / 4, 0, 0))
		return false;
	wbinvd();
	if (platform->engines != dxio_engine_count()) {
		dxio_printk(BIOS_ERR, "Vermeer DXIO: invalid engine count %u\n", platform->engines);
		return false;
	}
	for (size_t i = 0; i < dxio_engines; i++) {
		const struct dxio_engine *engine = &platform->engine[i];
		if (engine->type != 1)
			return false;
		dxio_printk(BIOS_INFO, "Vermeer DXIO: engine %zu BDF %02x MAC %08x link %08x state %u\n",
		       i, engine->devfn, engine->mac, engine->link,
		       (engine->training >> 8) & 0xff);
	}
	return true;
}

static bool restore_early_bus(void)
{
	if (!early_bus_active)
		return true;
	const pci_devfn_t root = PCI_DEV(0, 1, 3);
	pci_s_write_config32(root, PCI_PRIMARY_BUS, early_bus_original);
	const bool restored = pci_s_read_config32(root, PCI_PRIMARY_BUS) == early_bus_original;
	if (restored)
		early_bus_active = false;
	return restored;
}

/* Stock 09e4d83f normal (non-PLX) chipset branch, reached at state 7. */
static bool fixup_early_chipset(void)
{
	struct dxio_engine *chipset = &platform->engine[2];
	if (early_bus_active || !(chipset->link & BIT(1)) || chipset->devfn != PCI_DEVFN(1, 3))
		return false;
	const pci_devfn_t root = PCI_DEV(0, 1, 3);
	/* Vendor uses its fixed PCIe capability at 58, hence Link Status at 6a. */
	const uint16_t status = pci_s_read_config16(root, 0x6a);
	if (status == UINT16_MAX)
		return false;
	if (!(status & BIT(13))) {
		dxio_printk(BIOS_INFO, "Vermeer DXIO: early chipset link is not active yet\n");
		return true;
	}
	early_bus_original = pci_s_read_config32(root, PCI_PRIMARY_BUS);
	if (early_bus_original == UINT32_MAX)
		return false;
	const uint32_t temporary = (early_bus_original & 0xff0000ffU) | 0x00020200;
	early_bus_active = true;
	pci_s_write_config32(root, PCI_PRIMARY_BUS, temporary);
	if (pci_s_read_config32(root, PCI_PRIMARY_BUS) != temporary || !fetch_platform())
		return false;
	const uint32_t endpoint = pci_s_read_config32(PCI_DEV(2, 0, 0), PCI_VENDOR_ID);
	if (endpoint == UINT32_MAX || !(endpoint & 0xffff) || (endpoint & 0xffff) == 0xffff ||
	    (endpoint & 0xffff) == 0x10b5) {
		dxio_printk(BIOS_ERR, "Vermeer DXIO: unavailable or unsupported early endpoint %08x\n", endpoint);
		return false;
	}
	chipset = &platform->engine[2];
	if (chipset->type != 1 || !(chipset->link & BIT(1)) || chipset->devfn != PCI_DEVFN(1, 3))
		return false;
	chipset->devfn = 0x200; /* Legacy descriptor encodes endpoint bus 2 as bus << 8. */
	wbinvd();
	if (!command(0x23, 0, (uintptr_t)platform, dxio_platform_size() / 4, 0, 3))
		return false;
	dxio_printk(BIOS_INFO, "Vermeer DXIO: early chipset endpoint %08x remapped to bus 2\n", endpoint);
	return true;
}

/* Stock DxioPortMapping -> 09e4eb03 writes all 18 low-byte DevFunc entries. */
static bool map_port_devices(void)
{
	static const uint8_t defaults[] = {
		0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x11,
		0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x21, 0x29, 0x2a,
	};
	uint8_t map[ARRAY_SIZE(defaults)] = { 0 };
	bool used[ARRAY_SIZE(defaults)] = { false };
	uint32_t before[ARRAY_SIZE(defaults)];
	for (size_t i = 0; i < dxio_engines; i++) {
		const struct dxio_engine *e = &platform->engine[i];
		const unsigned int wrapper = e->mac & 0xff, port = (e->mac >> 8) & 0xff;
		if (wrapper > 1 || port > 7)
			return false;
		const size_t index = wrapper * 8 + port;
		if (map[index])
			return false;
		size_t j;
		for (j = 0; j < ARRAY_SIZE(defaults); j++)
			if (e->devfn == defaults[j])
				break;
		if (j == ARRAY_SIZE(defaults) || used[j])
			return false;
		used[j] = true;
		map[index] = e->devfn;
	}
	size_t next = 0;
	for (size_t i = 0; i < ARRAY_SIZE(map); i++) {
		if (!map[i]) {
			while (next < ARRAY_SIZE(defaults) && used[next])
				next++;
			if (next == ARRAY_SIZE(defaults))
				return false;
			map[i] = defaults[next];
			used[next++] = true;
		}
		before[i] = smn_read32(VERMEER_IOHC_MISC_SMN_BASE + 0xb8 + i * 4);
		if (before[i] == UINT32_MAX) {
			dxio_printk(BIOS_ERR, "Vermeer DXIO: DevFunc map %zu unavailable\n", i);
			return false;
		}
	}
	for (size_t i = 0; i < ARRAY_SIZE(map); i++) {
		const uint32_t reg = VERMEER_IOHC_MISC_SMN_BASE + 0xb8 + i * 4;
		const uint32_t value = (before[i] & ~0xffU) | map[i];
		smn_write32(reg, value);
		if (smn_read32(reg) != value) {
			dxio_printk(BIOS_ERR, "Vermeer DXIO: DevFunc map %zu readback failed\n", i);
			return false;
		}
	}
	dxio_printk(BIOS_INFO, "Vermeer DXIO: verified 18 DevFunc mappings at %08x\n",
	       VERMEER_IOHC_MISC_SMN_BASE + 0xb8);
	return true;
}

/*
 * 1.J5 DxioCfgBeforeReconfigCallback (09e46cfa), traced with the installed
 * OEM records through its 09e4d31b mapper. Normal/common-clock, default-EQ
 * fields are zero in all three records. Token 2a1 remains enabled: AmdSetup
 * offset 27f is Auto (0f) throughout the saved NVAR chain, so CBS does not
 * override its true PCD default. The two 10a/10b straps are unconditional ones.
 */
/*
 * Per-wrapper straps the stock 1.J5 AmdNbioPciePei writes before reconfig,
 * recorded by tools/emu_stock_pei.py (wrapper 0 strap 0x75 = 2, wrapper 1 = 3;
 * 0x99/0x9a are the MSI subsystem vendor/device IDs).
 */
static void write_stock_wrapper_straps(uint32_t index, unsigned int wrapper)
{
	static const struct { uint16_t strap; uint16_t value; } straps[] = {
		{ 0x05a, 1 }, { 0x07a, 0 }, { 0x084, 0 }, { 0x058, 0 }, { 0x002, 0 },
		{ 0x045, 1 }, { 0x046, 1 },
		{ 0x06e, 1 }, { 0x06f, 1 }, { 0x070, 1 }, { 0x071, 1 }, { 0x072, 1 },
		{ 0x073, 1 }, { 0x074, 1 },
		{ 0x0af, 1 }, { 0x0b0, 1 }, { 0x0b1, 1 }, { 0x0b2, 1 }, { 0x0b3, 1 },
		{ 0x0b4, 1 }, { 0x0b5, 1 }, { 0x0b6, 1 }, { 0x0b7, 1 }, { 0x0b8, 1 },
		{ 0x00b, 1 }, { 0x01d, 1 }, { 0x017, 0 },
		{ 0x09a, 0x7b86 }, { 0x099, 0x1462 },
	};
	smn_write32(index, 0x075 - 0x20000U);
	smn_write32(index + 4, 2 + wrapper);
	for (size_t i = 0; i < ARRAY_SIZE(straps); i++) {
		smn_write32(index, straps[i].strap - 0x20000U);
		smn_write32(index + 4, straps[i].value);
	}
	dxio_printk(BIOS_INFO, "Vermeer DXIO: wrapper %u stock straps written via %08x "
		    "(EQ 3,3,7,7,7,5, 0x75=%u, %zu more)\n", wrapper, index, 2 + wrapper,
		    ARRAY_SIZE(straps));
}

static uint32_t read_strap(uint32_t index, unsigned int strap)
{
	smn_write32(index, strap - 0x20000U);
	return smn_read32(index + 4);
}

static void dump_port_straps(uint32_t index, size_t engine, unsigned int port)
{
	const unsigned int first = 0xed + port * 0x61, end = first + 0x61;

	for (unsigned int s = first; s < end; s += 8) {
		printk(BIOS_INFO, "Vermeer strap e%zu %03x:", engine, s);
		for (unsigned int k = 0; k < 8 && s + k < end; k++)
			printk(BIOS_INFO, " %08x", read_strap(index, s + k));
		printk(BIOS_INFO, "\n");
	}
}

/* Full strap space of one wrapper, nonzero entries only, NOTICE level. */
static void dump_all_straps(const char *when, unsigned int wrapper)
{
	const uint32_t index = 0x090467ac + ((VERMEER_NBIO_HW_INDEX + wrapper * 4) << 12);
	const uint32_t saved = smn_read32(index);
	char line[160];
	size_t len = 0;
	unsigned int nonzero = 0;

	for (unsigned int s = 0; s < 0x3c8; s++) {
		const uint32_t v = read_strap(index, s);
		if (!v)
			continue;
		nonzero++;
		len += snprintf(line + len, sizeof(line) - len, " %03x=%x", s, v);
		if (len > sizeof(line) - 24) {
			printk(BIOS_NOTICE, "STRAPS %s w%u:%s\n", when, wrapper, line);
			len = 0;
		}
	}
	if (len)
		printk(BIOS_NOTICE, "STRAPS %s w%u:%s\n", when, wrapper, line);
	printk(BIOS_NOTICE, "STRAPS %s w%u: %u nonzero of 0x3c8\n", when, wrapper, nonzero);
	smn_write32(index, saved);
}

/*
 * CMOS-selected strap experiment (bank 2, ports 0x72/0x73), 2026-11-17.
 *  0xe3 = 0xa0 | attempts (gives up after 3), cleared at payload load
 *  0xe4 = mode, 0xe5 = A, 0xe6 = B
 *  mode 1: global strap A = B (both wrappers)
 *  mode 2: per-port offset A = B (GPU/NVMe ports)
 *  mode 3: per-port offsets A..B that read 0 -> 1 (GPU/NVMe ports)
 *  mode 4: global straps A..B (< 0xed) that read 0 -> 1 (both wrappers)
 *  mode 5: global straps A and B = 3 (both wrappers)
 *  modes 6/7/8/9: modes 2/3/4/1 on the GPU only (engine 0, wrapper 1)
 */
#define STRAPEXP_CTL	0xe3
static uint8_t strapexp_cmos(uint8_t idx)
{
	outb(idx, 0x72);
	return inb(0x73);
}
static void strapexp_cmos_write(uint8_t idx, uint8_t val)
{
	outb(idx, 0x72);
	outb(val, 0x73);
}

static void strapexp_write(uint32_t index, unsigned int strap, uint32_t value, const char *what)
{
	const uint32_t before = read_strap(index, strap);
	smn_write32(index, strap - 0x20000U);
	smn_write32(index + 4, value);
	printk(BIOS_NOTICE, "STRAPEXP %s %08x %03x: %x -> %x\n", what, index, strap, before,
	       read_strap(index, strap));
}

static void run_strap_experiment(void)
{
	const uint8_t ctl = strapexp_cmos(STRAPEXP_CTL);
	if ((ctl & 0xf0) != 0xa0)
		return;
	const unsigned int attempts = ctl & 0xf;
	const uint8_t mode = strapexp_cmos(0xe4), a = strapexp_cmos(0xe5), b = strapexp_cmos(0xe6);
	if (attempts >= 3) {
		printk(BIOS_NOTICE, "STRAPEXP mode %u A %02x B %02x: %u attempts, disabled\n",
		       mode, a, b, attempts);
		strapexp_cmos_write(STRAPEXP_CTL, 0);
		return;
	}
	strapexp_cmos_write(STRAPEXP_CTL, 0xa0 | (attempts + 1));
	printk(BIOS_NOTICE, "STRAPEXP start mode %u A %02x B %02x attempt %u\n",
	       mode, a, b, attempts + 1);
	/* 6..9 = 2, 3, 4, 1 restricted to the GPU (engine 0 / wrapper 1). */
	const bool gpu_only = mode >= 6 && mode <= 9;
	const uint8_t base_mode = mode == 6 ? 2 : mode == 7 ? 3 : mode == 8 ? 4 : mode == 9 ? 1 : mode;
	if (base_mode == 1 || base_mode == 4 || base_mode == 5) {
		for (unsigned int w = gpu_only ? 1 : 0; w < 2; w++) {
			const uint32_t index = 0x090467ac + ((VERMEER_NBIO_HW_INDEX + w * 4) << 12);
			if (base_mode == 1 && a < 0xed)
				strapexp_write(index, a, b, "global");
			if (base_mode == 5) {
				if (a < 0xed)
					strapexp_write(index, a, 3, "global");
				if (b < 0xed)
					strapexp_write(index, b, 3, "global");
			}
			if (base_mode == 4)
				for (unsigned int g = a; g <= b && g < 0xed; g++)
					if (!read_strap(index, g))
						strapexp_write(index, g, 1, "global");
		}
	}
	if (base_mode == 2 || base_mode == 3) {
		for (size_t i = 0; i < dxio_engines; i++) {
			if (i == 2 || (gpu_only && i == 1))
				continue;
			const uint32_t mac = platform->engine[i].mac;
			const unsigned int wrapper = mac & 0xff, port = (mac >> 8) & 0xff;
			const uint32_t index = 0x090467ac +
				((VERMEER_NBIO_HW_INDEX + wrapper * 4) << 12);
			const unsigned int base = 0xed + port * 0x61;
			if (base_mode == 2 && a < 0x61)
				strapexp_write(index, base + a, b, "port");
			if (base_mode == 3)
				for (unsigned int o = a; o <= b && o < 0x61; o++)
					if (!read_strap(index, base + o))
						strapexp_write(index, base + o, 1, "port");
		}
	}
	printk(BIOS_NOTICE, "STRAPEXP done\n");
}

static void strapexp_clear(void *unused)
{
	if ((strapexp_cmos(STRAPEXP_CTL) & 0xf0) == 0xa0) {
		strapexp_cmos_write(STRAPEXP_CTL, 0);
		printk(BIOS_NOTICE, "STRAPEXP cleared at payload load\n");
	}
}
BOOT_STATE_INIT_ENTRY(BS_PAYLOAD_LOAD, BS_ON_ENTRY, strapexp_clear, NULL);

static void write_tls_strap(uint32_t index, size_t engine, unsigned int port)
{
	const unsigned int strap = 0xfd + port * 0x61;
	const uint32_t before = read_strap(index, strap);

	smn_write32(index, strap - 0x20000U);
	smn_write32(index + 4, CONFIG_VERMEER_PCIE_TLS_STRAP_VALUE);
	printk(BIOS_INFO, "Vermeer strap e%zu %03x target link speed: %08x -> %08x (wrote %u)\n",
	       engine, strap, before, read_strap(index, strap),
	       CONFIG_VERMEER_PCIE_TLS_STRAP_VALUE);
}

static void write_gen4_probe_straps(uint32_t index, size_t engine, unsigned int port)
{
	static const struct { uint8_t rel; uint8_t value; } straps[] = {
		{ 0x10, 3 }, { 0x51, 4 }, { 0x54, 4 }, { 0x55, 4 }, { 0x5c, 4 }, { 0x5e, 4 },
	};

	for (size_t k = 0; k < ARRAY_SIZE(straps); k++) {
		const unsigned int strap = 0xed + port * 0x61 + straps[k].rel;
		const uint32_t before = read_strap(index, strap);

		smn_write32(index, strap - 0x20000U);
		smn_write32(index + 4, straps[k].value);
		printk(BIOS_INFO, "Vermeer strap e%zu %03x probe: %08x -> %08x (wrote %u)\n",
		       engine, strap, before, read_strap(index, strap), straps[k].value);
	}
}

static bool configure_ports_before_reconfig(void)
{
	unsigned int wrappers_done = 0;
	static const struct {
		uint16_t offset;
		uint32_t clear;
		uint32_t set;
	} settings[] = {
		{ 0x2d8, BIT(16), 0 }, { 0x374, BIT(11), 0 },
		{ 0x2d8, BIT(11), 0 }, { 0x374, BIT(8), 0 },
		{ 0x2d8, BIT(8) | BIT(9), 0 }, { 0x374, BIT(0) | BIT(1), 0 },
		{ 0x390, BIT(13), BIT(13) },
	};
	/* Validate all windows and register addresses before the first write. */
	for (size_t i = 0; i < dxio_engines; i++) {
		const uint32_t mac = platform->engine[i].mac;
		const unsigned int wrapper = mac & 0xff, port = (mac >> 8) & 0xff;
		if (wrapper > 1 || port > 7)
			return false;
		const uint32_t index = 0x090467ac + ((VERMEER_NBIO_HW_INDEX + wrapper * 4) << 12);
		if (smn_read32(index) == UINT32_MAX) {
			dxio_printk(BIOS_ERR, "Vermeer DXIO: strap window %08x unavailable\n", index);
			return false;
		}
		for (size_t j = 0; j < ARRAY_SIZE(settings); j++) {
			const uint32_t reg = 0x11140000 + VERMEER_NBIO_SMN_OFFSET +
				(wrapper << 22) + (port << 12) + settings[j].offset;
			if (smn_read32(reg) == UINT32_MAX)
				return false;
		}
	}
	if (CONFIG(VERMEER_PCIE_STRAP_DUMP)) {
		dump_all_straps("pre", 0);
		dump_all_straps("pre", 1);
	}
	for (size_t i = 0; i < dxio_engines; i++) {
		const uint32_t mac = platform->engine[i].mac;
		const unsigned int wrapper = mac & 0xff, port = (mac >> 8) & 0xff;
		const uint32_t index = 0x090467ac + ((VERMEER_NBIO_HW_INDEX + wrapper * 4) << 12);
		if (CONFIG(VERMEER_PCIE_STRAP_DUMP))
			dump_port_straps(index, i, port);
		/* Vendor WritePcieStrap encodes a write as (uint32_t)strap - 0x20000. */
		static const uint8_t stock_eq[] = { 3, 3, 7, 7, 7, 5 };
		for (unsigned int strap = 0x9f; strap <= 0xa4; strap++) {
			smn_write32(index, strap - 0x20000U);
			smn_write32(index + 4, CONFIG(VERMEER_PCIE_STOCK_STRAPS) ?
				    stock_eq[strap - 0x9f] : 0);
		}
		for (size_t j = 0; j < ARRAY_SIZE(settings); j++) {
			const uint32_t reg = 0x11140000 + VERMEER_NBIO_SMN_OFFSET +
				(wrapper << 22) + (port << 12) + settings[j].offset;
			const uint32_t before = smn_read32(reg);
			if (before == UINT32_MAX)
				return false;
			const uint32_t expected = (before & ~settings[j].clear) | settings[j].set;
			smn_write32(reg, expected);
			if (smn_read32(reg) != expected) {
				dxio_printk(BIOS_ERR, "Vermeer DXIO: pre-reconfig readback failed [%08x]\n", reg);
				return false;
			}
		}
		for (unsigned int strap = 0x10a; strap <= 0x10b; strap++) {
			smn_write32(index, strap + port * 0x61 - 0x20000U);
			smn_write32(index + 4, 1);
		}
		/* SPC Gen3 field: stock writes 1 (emulated with real PCDs), not 0. */
		smn_write32(index, 0xf9 + port * 0x61 - 0x20000U);
		smn_write32(index + 4, CONFIG(VERMEER_PCIE_STOCK_STRAPS) ? 1 : 0);
		if (CONFIG(VERMEER_PCIE_TLS_STRAP) && i != 2)
			write_tls_strap(index, i, port);
		if (CONFIG(VERMEER_PCIE_GEN4_STRAP_PROBE) && i != 2)
			write_gen4_probe_straps(index, i, port);
		if (CONFIG(VERMEER_PCIE_STRAP_DUMP))
			printk(BIOS_INFO, "Vermeer strap e%zu 09f readback %08x\n", i,
			       read_strap(index, 0x9f));
		if (CONFIG(VERMEER_PCIE_STOCK_STRAPS) && !(wrappers_done & BIT(wrapper))) {
			wrappers_done |= BIT(wrapper);
			write_stock_wrapper_straps(index, wrapper);
		}
		dxio_printk(BIOS_INFO, "Vermeer DXIO: engine %zu pre-reconfig setup programmed via %08x\n",
		       i, index);
	}
	if (CONFIG(VERMEER_PCIE_SPEED_STRAP_TEST)) {
		/* 2026-11-17: per-port +0x0d and +0x1b read 2 on every port before any
		   write (Gen3 if 0-based). Try 3 on the GPU/NVMe ports only. */
		for (size_t i = 0; i < dxio_engines; i++) {
			if (i == 2)
				continue;
			const uint32_t mac = platform->engine[i].mac;
			const unsigned int wrapper = mac & 0xff, port = (mac >> 8) & 0xff;
			const uint32_t index = 0x090467ac +
				((VERMEER_NBIO_HW_INDEX + wrapper * 4) << 12);
			static const unsigned int offs[] = { 0x0d, 0x1b };
			for (size_t k = 0; k < ARRAY_SIZE(offs); k++) {
				const unsigned int strap = 0xed + port * 0x61 + offs[k];
				const uint32_t before = read_strap(index, strap);
				smn_write32(index, strap - 0x20000U);
				smn_write32(index + 4, CONFIG_VERMEER_PCIE_SPEED_STRAP_VALUE);
				printk(BIOS_NOTICE, "SPEEDSTRAP e%zu w%u p%u %03x: %x -> %x (wrote %u)\n",
				       i, wrapper, port, strap, before, read_strap(index, strap),
				       CONFIG_VERMEER_PCIE_SPEED_STRAP_VALUE);
			}
		}
	}
	run_strap_experiment();
	if (CONFIG(VERMEER_PCIE_STRAP_DUMP)) {
		dump_all_straps("post", 0);
		dump_all_straps("post", 1);
	}
	return true;
}

/*
 * Stock wrapper callback 09e47efc runs after its child port callbacks at state 5.
 * The 1.J5 PCD database enables 38f and 2fd; 1bd is disabled. No immediate-token
 * setters for 38f/2fd were found in the extracted PEI images. Keep this selected
 * stock-default policy explicit; live CBS policy is not claimed to be captured.
 */
static bool configure_wrapper_training(unsigned int wrapper)
{
	static const struct {
		uint16_t offset;
		uint32_t preserve, set;
	} settings[] = {
		{ 0x18c, 0xfffffff0, 0 },
		{ 0x4d4, 0xfffffffb, 0x00000004 },
		{ 0x4d8, 0xfff0007f, 0x00064b80 },
		{ 0x4dc, 0xff07ffff, 0x00780000 },
		{ 0x080, 0x7fffffff, 0x80000000 },
	};
	if (wrapper > 1)
		return false;
	const uint32_t base = 0x11180000 + VERMEER_NBIO_SMN_OFFSET + (wrapper << 22);
	uint32_t before[ARRAY_SIZE(settings)];
	for (size_t i = 0; i < ARRAY_SIZE(settings); i++) {
		before[i] = smn_read32(base + settings[i].offset);
		if (before[i] == UINT32_MAX) {
			dxio_printk(BIOS_ERR, "Vermeer DXIO: wrapper %u register %03x unavailable\n",
				   wrapper, settings[i].offset);
			return false;
		}
	}
	for (size_t i = 0; i < ARRAY_SIZE(settings); i++) {
		const uint32_t reg = base + settings[i].offset;
		const uint32_t expected = (before[i] & settings[i].preserve) |
			(i ? settings[i].set : wrapper + 2);
		smn_write32(reg, expected);
		const uint32_t after = smn_read32(reg);
		dxio_printk(BIOS_INFO, "Vermeer DXIO: wrapper %u [%08x] %08x -> %08x expected %08x\n",
			   wrapper, reg, before[i], after, expected);
		if (after != expected)
			return false;
	}
	return true;
}

/*
 * Stock DxioCfgAfterReconfigCallback (09e47c7a, write at 09e47e41):
 * clear bit 15 at 0x11140080 + RBIndex*0x100000 + wrapper*0x400000 + MAC-port*0x1000.
 * The fetched engine MAC word supplies wrapper (byte 24) and port (byte 25).
 * Do this before ACKing RECONFIG_COMPLETE, not after training has started.
 */
static bool release_port_training(void)
{
	uint32_t regs[DXIO_MAX_ENGINES];
	uint32_t values[DXIO_MAX_ENGINES];
	for (size_t i = 0; i < dxio_engines; i++) {
		const uint32_t mac = platform->engine[i].mac;
		const unsigned int wrapper = mac & 0xff;
		const unsigned int port = (mac >> 8) & 0xff;
		if (wrapper > 1 || port > 7) {
			dxio_printk(BIOS_ERR, "Vermeer DXIO: invalid engine %zu MAC %08x\n", i, mac);
			return false;
		}
		regs[i] = 0x11140080 + VERMEER_NBIO_SMN_OFFSET + (wrapper << 22) + (port << 12);
		for (size_t j = 0; j < i; j++) {
			if (regs[j] == regs[i]) {
				dxio_printk(BIOS_ERR, "Vermeer DXIO: duplicate port mapping\n");
				return false;
			}
		}
		values[i] = smn_read32(regs[i]);
		dxio_printk(BIOS_INFO, "Vermeer DXIO: engine %zu control [%08x]=%08x\n",
		       i, regs[i], values[i]);
		if (values[i] == UINT32_MAX)
			return false;
	}
	/* Match stock: wrapper 0 children then wrapper 0 setup, followed by wrapper 1. */
	for (unsigned int wrapper = 0; wrapper < 2; wrapper++) {
		for (size_t i = 0; i < dxio_engines; i++) {
			if ((platform->engine[i].mac & 0xff) != wrapper)
				continue;
			const uint32_t expected = values[i] & ~BIT(15);
			smn_write32(regs[i], expected);
			const uint32_t after = smn_read32(regs[i]);
			dxio_printk(BIOS_INFO, "Vermeer DXIO: engine %zu release [%08x]=%08x expected %08x\n",
				   i, regs[i], after, expected);
			if (after != expected)
				return false;
		}
		if (!configure_wrapper_training(wrapper))
			return false;
	}
	return true;
}

void vermeer_dxio_init(void)
{
	struct smu_payload result;
	struct stopwatch sw;
	quiet_uart = false;
	shared_reset_started = false;
	dxio_initialized = false;
	event_history_count = 0;
	training_snapshot_count = 0;
	request_history_count = 0;
	request_history_dropped = 0;
	early_bus_active = false;
	/* This descriptor was recovered for this board and this installed CPU. */
	if (cpuid_eax(1) != 0x00a20f12) {
		dxio_printk(BIOS_ERR, "Vermeer DXIO: unsupported CPU, skipping native experiment\n");
		return;
	}
	if (!dxio_request(0x13, 0, 0, 0, 0, 0, &result) ||
	    result.msg[0] != 3 || result.msg[1] != 0x301) {
		dxio_printk(BIOS_ERR, "Vermeer DXIO: expected firmware interface 3.1\n");
		return;
	}
	dump_runtime_apob((const void *)(uintptr_t)CONFIG_PSP_APOB_DRAM_ADDRESS,
			  CONFIG_PSP_APOB_DRAM_SIZE);
	build_platform();
	if (!initialize_board_pads() || !configure_wrapper_base_policy())
		goto failed;
	dxio_printk(BIOS_INFO, "Vermeer DXIO: GPU max speed %u (link word 0x%08x), NVMe max speed %u (link word 0x%08x) before START; chipset early Gen1\n",
		    CONFIG_VERMEER_PCIE_GPU_MAX_SPEED, (unsigned int)platform->engine[0].link,
		    CONFIG_VERMEER_PCIE_MAX_SPEED, (unsigned int)platform->engine[1].link);
	dxio_printk(BIOS_INFO, "Vermeer DXIO: 1.J5 wrapper-after-reconfig policy enabled\n");
	dxio_printk(BIOS_INFO, "Vermeer DXIO: 1.J5 initial mailbox policy enabled\n");
	dxio_printk(BIOS_INFO, "Vermeer DXIO: stock descriptor and chipset early-training path enabled\n");
	/* Follow the installed vendor's DxioEarlyInitV2 ordering. */
	if (!command(0, 0, 0, 0, 0, 0) ||
	    !command(0x22, 0xe, 1, 0, 0, 0) ||
	    !command(0x22, 0xf, 1, 0, 0, 0) ||
	    !command(0x22, 0x10, 1, 0, 0, 0) ||
	    /* Stock tokens 221/15c default to 1; AM4 init overrides token 1e0 to 0. */
	    !command(0x22, 0x1f, 1, 0, 0, 0) ||
	    !command(0x22, 0x14, 1, 0, 0, 0) ||
	    !command(0x22, 0x0d, 0, 0, 0, 0) ||
	    !command(0x24, 0, 0, 0, 0, 0) ||
	    !command(0x23, 0, 0, 0, 1, 2) ||
	    !command(0x23, 0, 0, 0, 1, 5))
		goto failed;
	dxio_printk(BIOS_INFO, "Vermeer DXIO: DMA buffer %08x, %zu bytes, engines %u\n",
	       (unsigned int)(uintptr_t)platform, dxio_platform_size(), platform->engines);
	wbinvd();
	if (!command(0x23, 0, (uintptr_t)platform, dxio_platform_size() / 4, 0, 3) ||
	    /* Stock token 10d=1 selects option 9; boolean token 6e=1 sets parameter 23. */
	    !command(0x3a, 1, 0, 9, 1, 0) ||
	    !command(0x22, 0x23, 1, 0, 0, 0) ||
	    !command(0x307, 0, 0, 0, 0, 0))
		goto failed;
	stopwatch_init_msecs_expire(&sw, 10000);
	for (unsigned int events = 0; events < 256 && !stopwatch_expired(&sw); events++) {
		if (!dxio_request(9, 0, 0, 0, 0, 0, &result) || (result.msg[0] & 0xff) != 3)
			goto failed;
		const uint32_t kind = result.msg[1] & 0xff;
		const uint32_t state = result.msg[2];
		record_event(kind, state, result.msg[3]);
		if (kind == 4) {
			post_code(state ? 0xc9 : 0xc8);
			if (!shared_reset(result.msg[3], state))
				goto failed;
			if (quiet_uart)
				capture_training_snapshot(kind, state, result.msg[3]);
		} else if (kind == 2) {
			dxio_printk(BIOS_INFO, "Vermeer DXIO: initialization state %u\n", state);
			post_code(0xa0 | (state & 0xf));
			if (state == 8) {
				dxio_printk(BIOS_INFO, "Vermeer DXIO: ACK exit-only snapshot enabled, TSC %lu MHz, poll budget 1048576\n",
					   tsc_freq_mhz());
				dxio_printk(BIOS_INFO, "Vermeer DXIO: entering serial-free event service; checkpoint history stays active\n");
				quiet_uart = true;
			}
			if (state == 15 && (!fetch_platform() || !map_port_devices() ||
					    !configure_ports_before_reconfig()))
				goto failed;
			if (state == 5 && !release_port_training())
				goto failed;
			if (state == 7 && !fixup_early_chipset())
				goto failed;
			if (state == 7 || state == 8 || state == 13)
				capture_training_snapshot(kind, state, result.msg[3]);
		} else if (kind != 0) {
			dxio_printk(BIOS_ERR, "Vermeer DXIO: unsupported event type %u\n", kind);
			goto failed;
		}
		/*
		 * Stock DxioEarlyInitV2 has two service-loop passes. State 5 ends
		 * reconfiguration only; the outer routine ACKs it and re-enters the
		 * loop to process vetting/reset/training events. Do not fetch here:
		 * the SMU rejects request 0x14 while that next phase is running.
		 * The vendor returns at state 13 or event kind 0 without an ACK.
		 */
		if (kind == 0 || (kind == 2 && state == 13)) {
			post_code(0xd8);
			if (quiet_uart) {
				quiet_uart = false;
				uart_init(CONFIG_UART_FOR_CONSOLE);
			}
			dump_event_history();
			dump_training_snapshots();
			if (!fetch_platform() || !restore_early_bus())
				goto failed;
			dxio_initialized = true;
			for (size_t offset = 0; offset < dxio_platform_size(); offset += 16) {
				uint32_t words[4];
				memcpy(words, (const uint8_t *)platform + offset, sizeof(words));
				dxio_printk(BIOS_INFO, "Vermeer DXIO final descriptor +%03zx %08x %08x %08x %08x\n",
					   offset, words[0], words[1], words[2], words[3]);
			}
			for (size_t i = 0; i < dxio_engines; i++) {
				const struct dxio_engine *engine = &platform->engine[i];
				const unsigned int training = (engine->training >> 8) & 0xff;
				/* Stock DxioUpdatePortTrainingStatus at09e4ca83 accepts0e only. */
				dxio_printk(BIOS_INFO, "Vermeer DXIO final engine %zu state %u: stock criterion %s\n",
					   i, training, training == 14 && (engine->link & 1) ? "success" : "failed");
			}
			dump_request_history();
			dxio_printk(BIOS_INFO, "Vermeer DXIO: firmware event sequence finished; inspect link status\n");
			return;
		}
		if (!command(0x308, 0, 0, 0, 0, 0))
			goto failed;
		/* High bit marks a snapshot AFTER ACK, rather than before ACK. */
		if (quiet_uart && (kind == 4 || (kind == 2 && state == 8)))
			capture_training_snapshot(kind | 0x100, state, result.msg[3]);
		mdelay(1);
	}
	post_code(0xd9);
	(void)restore_early_bus();
	if (quiet_uart) {
		quiet_uart = false;
		uart_init(CONFIG_UART_FOR_CONSOLE);
	}
	dump_event_history();
	dump_training_snapshots();
	dump_request_history();
	dxio_printk(BIOS_ERR, "Vermeer DXIO: native initialization timed out\n");
	return;
failed:
	post_code(0xda);
	(void)restore_early_bus();
	if (quiet_uart) {
		quiet_uart = false;
		uart_init(CONFIG_UART_FOR_CONSOLE);
	}
	dump_event_history();
	dump_training_snapshots();
	dump_request_history();
	dxio_printk(BIOS_ERR, "Vermeer DXIO: native initialization stopped; see last request/event\n");
}
