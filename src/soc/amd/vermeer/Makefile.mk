# SPDX-License-Identifier: BSD-3-Clause

ifeq ($(CONFIG_SOC_AMD_VERMEER),y)

# Beware that all-y also adds the compilation unit to verstage on PSP
all-y		+= aoac.c
all-y		+= i2c.c

# all_x86-y adds the compilation unit to all stages that run on the x86 cores
all_x86-y	+= gpio.c
all_x86-y	+= uart.c

bootblock-y	+= early_fch.c
bootblock-y	+= espi_util.c

ramstage-y	+= acpi.c
ramstage-y	+= ccx.c
ramstage-y	+= ap_stub.S
ramstage-y	+= chip.c
ramstage-y	+= cpu.c
ramstage-$(CONFIG_VERMEER_NATIVE_DXIO) += dxio.c
ramstage-y	+= fch.c
ramstage-y	+= io_init.c
ramstage-y	+= mca.c
ramstage-y	+= memmap.c
ramstage-y	+= pci_irq_routing.c
ramstage-y	+= root_complex.c
ramstage-y	+= usb.c
all-$(CONFIG_VERMEER_IRQ_PROBE) += irq_probe.c
ramstage-y	+= pcie_hide.c
ramstage-$(CONFIG_VERMEER_CCX_SMU_TABLE) += ccx_table.c
ramstage-$(CONFIG_VERMEER_FCH_IRQ_STOCK) += fch_irq_stock.c
ramstage-$(CONFIG_VERMEER_SMU_DXE_REPLAY) += smu_dxe_replay.c
ramstage-$(CONFIG_VERMEER_STOCK_READBACK) += stock_readback.c
ramstage-$(CONFIG_VERMEER_CCX_PEI_SEQ) += ccx_pei_seq.c
ramstage-$(CONFIG_VERMEER_CCX_MASKED_ONLY) += ccx_pei_seq.c
ramstage-$(CONFIG_VERMEER_FCH_STOCK_VALUES) += fch_stock.c
ramstage-$(CONFIG_VERMEER_PCI_STOCK_VALUES) += pci_stock.c
ramstage-$(CONFIG_VERMEER_STOCK_HANDOFF) += stock_handoff.c
ramstage-$(CONFIG_VERMEER_PSP_BOOTDONE_TEST) += psp_bootdone_test.c
ramstage-$(CONFIG_VERMEER_CPU_EXTRAS) += cpu_extras.c
ramstage-$(CONFIG_VERMEER_SMBIOS_DIMMS) += smbios_dimm.c
ramstage-$(CONFIG_VERMEER_CPPC_PCC) += cppc_pcc.c
ramstage-$(CONFIG_VERMEER_SMI_TRACE) += smi_selftest.c
ramstage-y	+= apic_ext.c

smm-y		+= gpio.c
smm-y		+= root_complex.c
smm-y		+= smihandler.c
smm-$(CONFIG_DEBUG_SMI) += uart.c

CPPFLAGS_common += -I$(src)/soc/amd/vermeer/include
CPPFLAGS_common += -I$(src)/soc/amd/vermeer/acpi

#
# AMD firmware: there is no amdfwtool support for Vermeer (PSP ID 0xBC0B0500) and no
# public blob set, so the vendor image's directories are reused as they are. Only the
# BIOS directory entries 0x61 (APOB destination) and 0x62 (BIOS reset image) are
# rewritten, see patch_amdfw.py.
#

VERMEER_VENDOR_IMAGE := $(call strip_quotes,$(CONFIG_VERMEER_VENDOR_IMAGE))

# An extracted directory keeps the complete AMDFW address space, including
# the PSP's original directory offsets. Board ID areas live in separate files.
ifneq ($(wildcard $(VERMEER_VENDOR_IMAGE)/.),)
vermeer_amdfw := $(VERMEER_VENDOR_IMAGE)/amdfw.bin
else
vermeer_amdfw := $(VERMEER_VENDOR_IMAGE)
endif

# The PSP directories retain the vendor patch, but the x86 updater reads CBFS.
# A20F12 maps to equivalent processor revision A212 in the common AMD loader.
$(obj)/vermeer_microcode_a212.bin: $(vermeer_amdfw) \
		$(src)/soc/amd/vermeer/extract_microcode.py \
		$(src)/soc/amd/vermeer/patch_amdfw.py
	python3 -I $(src)/soc/amd/vermeer/extract_microcode.py \
		--vendor $(vermeer_amdfw) --revision 0xa212 --output $@

cbfs-files-y += cpu_microcode_a212.bin
cpu_microcode_a212.bin-file := $(obj)/vermeer_microcode_a212.bin
cpu_microcode_a212.bin-type := microcode
cpu_microcode_a212.bin-align := 16

# The bootblock as the PSP copies it to DRAM: the ELF's single PT_LOAD area, uncompressed
# (the vendor's 0x62 entries have the compression flag clear). It runs at its link
# address; the PSP starts the BSP at the last 16 bytes.
PSP_BIOSBIN_FILE=$(obj)/amd_biospsp.img
PSP_ELF_FILE=$(objcbfs)/bootblock_fixed_data.elf
PSP_BIOSBIN_SIZE=$(shell $(READELF_bootblock) -Wl $(PSP_ELF_FILE) | grep LOAD | awk '{print $$5}')
PSP_BIOSBIN_DEST=$(shell $(READELF_bootblock) -Wl $(PSP_ELF_FILE) | grep LOAD | awk '{print $$3}')

$(PSP_BIOSBIN_FILE): $(PSP_ELF_FILE) $(AMDCOMPRESS)
	rm -f $@
	@printf "    AMDCOMPRS  $(subst $(obj)/,,$(@))\n"
	$(AMDCOMPRESS) --infile $(PSP_ELF_FILE) --outfile $@ --elfcopy \
		--maxsize $(PSP_BIOSBIN_SIZE)

# The AMDFW region: the vendor's first VERMEER_AMDFW_SIZE bytes with the patched
# directories. The BIOS reset image goes into the BIOS_BIN region.
$(obj)/amdfw.rom: $(PSP_BIOSBIN_FILE) $(obj)/fmap_config.h $(vermeer_amdfw) \
		$(src)/soc/amd/vermeer/patch_amdfw.py
	@printf "    AMDFWPATCH $(subst $(obj)/,,$(@))\n"
	python3 -I $(src)/soc/amd/vermeer/patch_amdfw.py \
		--vendor $(vermeer_amdfw) \
		--size $(CONFIG_VERMEER_AMDFW_SIZE) \
		--bios-bin $(PSP_BIOSBIN_FILE) \
		--bios-bin-offset $(call get_fmap_value,FMAP_SECTION_BIOS_BIN_START) \
		--bios-bin-region-size $(call get_fmap_value,FMAP_SECTION_BIOS_BIN_SIZE) \
		--bios-bin-dest $(PSP_BIOSBIN_DEST) \
		--apob-dest $(CONFIG_PSP_APOB_DRAM_ADDRESS) \
		--output $@

# Even though the target is called bootblock.bin it is the whole AMD firmware region;
# the name is mandatory for the 'add_bootblock' directive.
$(objcbfs)/bootblock.bin: $(obj)/amdfw.rom
	cp $< $@

# Board-specific vendor areas kept at their original offsets (see the board's FMAP),
# e.g. the board ID that MSI's Flash BIOS button checks. A board lists their FMAP
# region names in VERMEER_VENDOR_REGIONS.
vendor_region_file = $(obj)/vendor_$(1).bin

ifneq ($(vermeer_amdfw),$(VERMEER_VENDOR_IMAGE))
$(obj)/vendor_%.bin: $(VERMEER_VENDOR_IMAGE)/%.bin $(obj)/fmap_config.h
	@printf "    VENDOR     $*\n"
	test "$$(wc -c < $<)" -eq $$(( $(call get_fmap_value,FMAP_SECTION_$*_SIZE) ))
	cp $< $@
else
$(obj)/vendor_%.bin: $(VERMEER_VENDOR_IMAGE) $(obj)/fmap_config.h
	@printf "    VENDOR     $*\n"
	dd if=$(VERMEER_VENDOR_IMAGE) of=$@ bs=4096 status=none \
		skip=$$(( $(call get_fmap_value,FMAP_SECTION_$*_START) / 4096 )) \
		count=$$(( $(call get_fmap_value,FMAP_SECTION_$*_SIZE) / 4096 ))
endif

$(objcbfs)/bootblock.bin: $$(foreach r,$$(VERMEER_VENDOR_REGIONS),$$(call vendor_region_file,$$(r)))

ifeq ($(CONFIG_VERMEER_APOB_NV_CACHE),y)
# board-fast.fmd: the vendor area is AMDFW + RW_MRC_CACHE (APOB_NV) + AMDFW_HI.
VERMEER_AMDFW_REGIONS ?= AMDFW RW_MRC_CACHE AMDFW_HI
else
VERMEER_AMDFW_REGIONS ?= AMDFW
endif

# Boards can expose vendor NVRAM as separate terminal FMAP regions. Derive
# each slice from FMAP so changing the layout cannot shift the copied bytes.
amdfw_split = \
	$(foreach r,$(VERMEER_AMDFW_REGIONS), \
		dd if=$(2) of=$(2).$(r) bs=4096 status=none \
			skip=$$(( $(call get_fmap_value,FMAP_SECTION_$(r)_START) / 4096 )) \
			count=$$(( $(call get_fmap_value,FMAP_SECTION_$(r)_SIZE) / 4096 )) && \
		$(CBFSTOOL) $(1) write -u -r $(r) -f $(2).$(r) &&) true

add_bootblock = \
	$(call amdfw_split,$(1),$(2)) && \
	$(CBFSTOOL) $(1) write -u -r BIOS_BIN -f $(PSP_BIOSBIN_FILE) --fill-upward \
	$(foreach r,$(VERMEER_VENDOR_REGIONS), && \
	$(CBFSTOOL) $(1) write -u -r $(r) -f $(call vendor_region_file,$(r)))

endif # ($(CONFIG_SOC_AMD_VERMEER),y)
