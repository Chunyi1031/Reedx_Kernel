// SPDX-License-Identifier: GPL-2.0-only
/**
 * kernel/cpu/cpu.c
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#include <cpu.h>
#include <mm/pmm.h>
#include <mm/vmm.h>

void cpuid(uint32_t leaf, uint32_t *eax, uint32_t *ebx,uint32_t *ecx, uint32_t *edx) {
    __asm__ volatile("cpuid"
        : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
        : "a"(leaf), "c"(0));
}

#define CPUID_EXT_BASE    0x80000000U
#define CPUID_EXT_FEATURES 0x80000001U
#define CPUID_EXT_BRAND0  0x80000002U
#define CPUID_EXT_CACHE   0x80000006U
#define CPUID_EXT_ADDR    0x80000008U

static cpuinfo_x86_t g_cpu_info;

//获取当前CPU信息
cpuinfo_x86_t* GetCpuInfo(void){
    if(g_cpu_info.initialized)return &g_cpu_info;
    memset(&g_cpu_info, 0, sizeof(g_cpu_info));
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
    //基本叶:最大叶号与厂商标识
    cpuid(0, &eax, &ebx, &ecx, &edx);
    g_cpu_info.cpuid_level = (int)eax;
    memcpy(g_cpu_info.x86_vendor_id + 0, &ebx, 4);
    memcpy(g_cpu_info.x86_vendor_id + 4, &edx, 4);
    memcpy(g_cpu_info.x86_vendor_id + 8, &ecx, 4);
    g_cpu_info.x86_vendor_id[12] = 0;
    //叶1:family/model/stepping、特性位、APIC ID、CLFLUSH行宽
    if(g_cpu_info.cpuid_level >= 1){
        cpuid(1, &eax, &ebx, &ecx, &edx);
        uint32_t family = (eax >> 8) & 0xF;
        uint32_t model  = (eax >> 4) & 0xF;
        if(family == 0xF)family += (eax >> 20) & 0xFF;
        if(family == 6 || family == 0xF)model += ((eax >> 16) & 0xF) << 4;
        g_cpu_info.x86 = (u8)family;
        g_cpu_info.x86_model = (u8)model;
        g_cpu_info.x86_stepping = (u8)(eax & 0xF);
        g_cpu_info.x86_capability[0] = edx;
        g_cpu_info.x86_capability[1] = ecx;
        g_cpu_info.initial_apicid = (u16)(ebx >> 24);
        g_cpu_info.apicid = g_cpu_info.initial_apicid;
        g_cpu_info.logical_proc_id = (u16)(ebx >> 24);
        uint32_t clflush = ((ebx >> 8) & 0xFF) * 8;
        g_cpu_info.x86_clflush_size = (u16)clflush;
        g_cpu_info.x86_cache_alignment = (int)clflush;
    }
    //扩展叶
    cpuid(CPUID_EXT_BASE, &eax, &ebx, &ecx, &edx);
    g_cpu_info.extended_cpuid_level = eax;
    if(g_cpu_info.extended_cpuid_level >= CPUID_EXT_FEATURES){
        cpuid(CPUID_EXT_FEATURES, &eax, &ebx, &ecx, &edx);
        g_cpu_info.x86_capability[2] = edx;
        g_cpu_info.x86_capability[3] = ecx;
    }
    //品牌字符串
    if(g_cpu_info.extended_cpuid_level >= CPUID_EXT_BRAND0 + 2){
        for(int i = 0; i < 3; i++){
            cpuid(CPUID_EXT_BRAND0 + (uint32_t)i, &eax, &ebx, &ecx, &edx);
            memcpy(g_cpu_info.x86_model_id + i * 16 + 0, &eax, 4);
            memcpy(g_cpu_info.x86_model_id + i * 16 + 4, &ebx, 4);
            memcpy(g_cpu_info.x86_model_id + i * 16 + 8, &ecx, 4);
            memcpy(g_cpu_info.x86_model_id + i * 16 + 12, &edx, 4);
        }
        g_cpu_info.x86_model_id[48] = 0;
        char *p = g_cpu_info.x86_model_id;
        while(*p == ' ')p++;
        if(p != g_cpu_info.x86_model_id)memmove(g_cpu_info.x86_model_id, p, strlen(p) + 1);
    }
    //L2缓存大小(KB)
    if(g_cpu_info.extended_cpuid_level >= CPUID_EXT_CACHE){
        cpuid(CPUID_EXT_CACHE, &eax, &ebx, &ecx, &edx);
        g_cpu_info.x86_cache_size = ecx >> 16;
    }
    //物理/虚拟地址位宽与最大核心数
    if(g_cpu_info.extended_cpuid_level >= CPUID_EXT_ADDR){
        cpuid(CPUID_EXT_ADDR, &eax, &ebx, &ecx, &edx);
        g_cpu_info.x86_phys_bits = (u8)(eax & 0xFF);
        g_cpu_info.x86_virt_bits = (u8)((eax >> 8) & 0xFF);
        if((ecx & 0xFF) > 0)g_cpu_info.x86_max_cores = (u16)((ecx & 0xFF) + 1);
    }
    //叶7结构特性位
    if(g_cpu_info.cpuid_level >= 7){
        cpuid(7, &eax, &ebx, &ecx, &edx);
        g_cpu_info.x86_capability[4] = ebx;
        g_cpu_info.x86_capability[5] = ecx;
    }
    g_cpu_info.initialized = 1;
    return &g_cpu_info;
}