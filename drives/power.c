// SPDX-License-Identifier: GPL-2.0-only
/**
 * drives/power.c
 * 
 * Copyright (C) 2026 Liu Chunyi
 * 
 */
#include <acpi/power.h>
#include <idt.h>
#include <delay.h>
#include <io.h>
#include <print.h>
#include <efi.h>
#include <task.h>
#include <fs.h>
#include <mm/pgtables.h>
#include <mm/vmm.h>

//从DSDT的\_S5包里取SLP_TYPa
static int acpi_dsdt_slp_typ(struct acpi_table_fadt *fadt, uint8_t *out){
    uintptr_t phys = 0;
    if(fadt->header.length >= 148 && fadt->Xdsdt)phys = (uintptr_t)fadt->Xdsdt;
    if(!phys)phys = (uintptr_t)fadt->dsdt;
    if(!phys)return -1;
    struct acpi_table_header *h = (struct acpi_table_header*)PHYS_TO_VIRT(phys);
    if(memcmp(h->signature, "DSDT", 4) != 0)return -1;
    uint32_t len = h->length;
    if(len < 36 || len > 0x100000)return -1;
    uint8_t *p = (uint8_t*)h;
    //扫Name("_S5", Package{...})
    for(uint32_t i = 36;i + 8 < len;i ++){
        if(p[i] != '_' || p[i+1] != 'S' || p[i+2] != '5' || p[i+3] != '_')continue;
        uint32_t j = i + 4;
        if(p[j] != 0x12)continue;//必须是PackageOp
        j ++;
        //跳过PkgLength
        uint8_t pk = p[j];
        if((pk & 0xC0) == 0x00)j += 1;
        else if((pk & 0xC0) == 0x40)j += 2;
        else if((pk & 0xC0) == 0x80)j += 3;
        else j += 4;
        //跳过元素个数
        if(p[j] & 0x80)j += 2; else j += 1;
        //第一个元素就是SLP_TYPa
        if(j + 2 < len){
            if(p[j] == 0x0A){ *out = p[j+1]; return 0; }//BytePrefix
            if(p[j] == 0x0B){ *out = p[j+1]; return 0; }//WordPrefix
            if(p[j] == 0x0C){ *out = p[j+1]; return 0; }//DWordPrefix
            if(p[j] == 0x00){ *out = 0; return 0; }//Zero
            if(p[j] == 0x01){ *out = 1; return 0; }//One
        }
        break;
    }
    return -1;
}

void poweroff_acpi(struct acpi_table_fadt* fadt){
    //检查FADT表
	if(!fadt)return;
    if(memcmp(fadt->header.signature,ACPI_SIG_FADT,4) != 0)return;
    //获取PML1a IO端口并检查
	uint32_t pm1a_cnt_addr = fadt->pm1a_control_block;
	if(pm1a_cnt_addr == 0)return;
	uint8_t slp_typa = 5;
	uint8_t slp_typb = 5;
	if(acpi_dsdt_slp_typ(fadt, &slp_typa) != 0)slp_typa = 5;
	slp_typb = slp_typa;
    //读PM1_CNT当前值
	uint16_t pm1a_val = inw(pm1a_cnt_addr);
	uint16_t pm1b_val = 0;
	if(fadt->pm1b_control_block)pm1b_val = inw(fadt->pm1b_control_block);
    //清除SLP_TYP和，保留SCI_EN等
	uint16_t mask = (7 << 10) | (1 << 13);
	pm1a_val &= ~mask;
	pm1a_val |= ((slp_typa & 0x7) << 10) | (1 << 13);
	outw(pm1a_cnt_addr, pm1a_val);//写入PML1a
    io_wait();
    //写入PML1b
	if(fadt->pm1b_control_block){
		pm1b_val &= ~mask;
		pm1b_val |= ((slp_typb & 0x7) << 10) | (1 << 13);
		outw(fadt->pm1b_control_block, pm1b_val);
        io_wait();
	}
	mdelay(10);//延迟已等待生效
    //重试
	pm1a_val = ((slp_typa & 0x7) << 10) | (1 << 13);
	outw(pm1a_cnt_addr, pm1a_val);
	if(fadt->pm1b_control_block){
		pm1b_val = ((slp_typb & 0x7) << 10) | (1 << 13);
		outw(fadt->pm1b_control_block, pm1b_val);
	}
	mdelay(10);//延迟已等待生效
}

void reset_acpi(struct acpi_table_fadt* fadt){
	//检查FADT表
	if(!fadt)return;
    if(memcmp(fadt->header.signature,ACPI_SIG_FADT,4) != 0)return;
	//获取寄存器值
	uintptr_t addr = fadt->reset_register.address;
	uint8_t value = fadt->reset_value;
	uint8_t space_id = fadt->reset_register.space_id;
	//检查寄存器值
	if((!addr) || (addr == 0xAFAFAFAFAFAFAFAF))return;
	if((value == 0) || (value == 0xAF))return;
	//执行
	switch (space_id){
		case ACPI_GAS_SYSTEM_MEMORY:{
			uint8_t *reg = (uint8_t*)PHYS_TO_VIRT(addr);
			*reg = value;
			break;
		}
		case ACPI_GAS_SYSTEM_IO:
			outb(addr,value);
			io_wait();
			break;
		case ACPI_GAS_PCI:
			//PCI ... 后续实现
			break;
		default:
			return;
	}
	mdelay(10);//延迟已等待生效
	//如果失败，再次执行
	switch (space_id){
		case ACPI_GAS_SYSTEM_MEMORY:{
			uint8_t *reg = (uint8_t*)PHYS_TO_VIRT(addr);
			*reg = value;
			break;
		}
		case ACPI_GAS_SYSTEM_IO:
			outb(addr,value);
			io_wait();
			break;
		case ACPI_GAS_PCI:
			//PCI ... 后续实现
			break;
		default:
			return;
	}
	mdelay(10);//延迟已等待生效
}

//https://wiki.osdev.org/Reboot
void reset_legacy(){
	uint8_t good = 0x02;
    while (good & 0x02)
        good = inb(0x64);
    outb(0x64, 0xFE);
}

//结束所有用户任务
static void kill_all_user_tasks(){
	task_struct* tasks[64];
	int n = TaskGetAll(tasks, 64);
	for(int i = 0; i < n; i++){
		task_struct* t = tasks[i];
		if(!t || !t->mm)continue;//非用户任务
		if(t == current_task)continue;//当前任务的内核栈正在使用中
		TaskKill(t);//释放内核栈、用户地址空间与task_struct
	}
}

void SYSTEM_Shutdown(){
	printk(PRINTK_INFO"The machine will shutdown!");
	FsSync();//把块缓存里的脏页落盘
	mdelay(100);
	kill_all_user_tasks();//结束所有用户任务
	cli();
	//ACPI关机
	struct acpi_table_fadt* fadt = SYSTEM_ACPI.fadt;
	if(fadt && memcmp(fadt->header.signature,ACPI_SIG_FADT,4) == 0)poweroff_acpi(fadt);
	//QEMU/Bochs/VirtualBox虚拟机端口关机
	outw(0xB004, 0x2000);
	outw(0x604, 0x2000);
	outw(0x4004, 0x3400);
	outw(0x600, 0x34);
	sti();
	printk(PRINTK_ERR"Shutdown failed!");
}
__attribute__((ms_abi, target("no-sse")))
static void uefi_reset_system(void){
	UEFI_RuntimeServices->ResetSystem(EfiResetCold, 0, 0, NULL);
}

void SYSTEM_Restart(){
	struct acpi_table_fadt* fadt = SYSTEM_ACPI.fadt;
	if(!fadt)return;
	if(memcmp(fadt->header.signature,ACPI_SIG_FADT,4) != 0)return;
	printk(PRINTK_INFO"The machine will reboot!");
	FsSync();//先把块缓存里的脏页落盘
	mdelay(100);
	kill_all_user_tasks();//结束所有用户任务
	cli();
	if(UEFI_UseRT && UEFI_RuntimeServices->ResetSystem){
		uintptr_t saved_cr3 = get_cr3();
		if(saved_cr3 != KERNEL_PML4)set_cr3(KERNEL_PML4);
		uefi_reset_system();
		if(get_cr3() != saved_cr3)set_cr3(saved_cr3);//未重启成功则恢复原页表
		mdelay(100);
		early_printk("UEFI Runtime Services restart failed!Try to ACPI shutdown\n");
	}
	reset_acpi(fadt);
	early_printk("ACPI reboot failed!Try to VM shutdown\n");
	outb(0x64, 0xFE);
	sti();
	printk(PRINTK_ERR"Restart failed!");
}

void SYSTEM_Halt(){
	printk("The machine will halt!");
	FsSync();//先把块缓存里的脏页落盘
	kill_all_user_tasks();//结束所有用户任务
	mdelay(500);
	cli();
	SYSTEM_STOP();
}