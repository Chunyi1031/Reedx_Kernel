// SPDX-License-Identifier: GPL-2.0-only
/**
 * include/cpu.h
 * 
 * CPU相关初始化、检测与特性管理
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#ifndef _CPU_H_
#define _CPU_H_

#include <klib.h>

#define NVMXINTS 3  //VMX能力MSR数量
#define NCAPINTS 23 //CPU特性数量
#define NBUGINTS 2  //CPU bug数量


typedef struct cpuinfo_x86 {
	u8			x86;		/* CPU family */
	u8			x86_vendor;	/* CPU vendor */
	u8			x86_model;
	u8			x86_stepping;
#ifdef ARCH_X86_64
	/* Number of 4K pages in DTLB/ITLB combined(in pages): */
	int			x86_tlbsize;
#endif
	u32			vmx_capability[NVMXINTS];
	u8			x86_virt_bits;
	u8			x86_phys_bits;
	/* CPUID returned core id bits: */
	u8			x86_coreid_bits;
	u8			cu_id;
	/* Max extended CPUID function supported: */
	u32			extended_cpuid_level;
	/* Maximum supported CPUID level, -1=no CPUID: */
	int			cpuid_level;
	/*
	 * Align to size of unsigned long because the x86_capability array
	 * is passed to bitops which require the alignment. Use unnamed
	 * union to enforce the array is aligned to size of unsigned long.
	 */
	union {
		u32		x86_capability[NCAPINTS + NBUGINTS];
		unsigned long	x86_capability_alignment;
	};
	char			x86_vendor_id[16];
	char			x86_model_id[64];
	/* in KB - valid for CPUS which support this call: */
	unsigned int		x86_cache_size;
	int			x86_cache_alignment;	/* In bytes */
	/* Cache QoS architectural values, valid only on the BSP: */
	int			x86_cache_max_rmid;	/* max index */
	int			x86_cache_occ_scale;	/* scale to bytes */
	int			x86_cache_mbm_width_offset;
	int			x86_power;
	unsigned long		loops_per_jiffy;
	/* cpuid returned max cores value: */
	u16			x86_max_cores;
	u16			apicid;
	u16			initial_apicid;
	u16			x86_clflush_size;
	/* number of cores as seen by the OS: */
	u16			booted_cores;
	/* Physical processor id: */
	u16			phys_proc_id;
	/* Logical processor id: */
	u16			logical_proc_id;
	/* Core id: */
	u16			cpu_core_id;
	u16			cpu_die_id;
	u16			logical_die_id;
	/* Index into per_cpu list: */
	u16			cpu_index;
	u32			microcode;
	/* Address space bits used by the cache internally */
	u8			x86_cache_bits;
	unsigned		initialized : 1;
} cpuinfo_x86_t;

void cpuid(uint32_t leaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx);//cpuid指令封装
cpuinfo_x86_t* GetCpuInfo(void);//获取当前CPU信息

#endif