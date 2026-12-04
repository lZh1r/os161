/*
 * Copyright (c) 2000, 2001, 2002, 2003, 2004, 2005, 2008, 2009
 *	The President and Fellows of Harvard College.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the University nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE UNIVERSITY AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE UNIVERSITY OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#ifndef _VM_H_
#define _VM_H_

/*
 * VM system-related definitions.
 *
 * You'll probably want to add stuff here.
 */


#include <machine/vm.h>
#include <spinlock.h>

/* Fault-type arguments to vm_fault() */
#define VM_FAULT_READ        0    /* A read was attempted */
#define VM_FAULT_WRITE       1    /* A write was attempted */
#define VM_FAULT_READONLY    2    /* A write to a readonly page was attempted*/

/* Initialization function */
void vm_bootstrap(void);

/* Fault handling function called by trap code */
int vm_fault(int faulttype, vaddr_t faultaddress);

/* Allocate/free kernel heap pages (called by kmalloc/kfree) */
vaddr_t alloc_kpages(unsigned npages);
void free_kpages(vaddr_t addr);

////// COREMAP //////

enum coremap_entry_type {
    CORE_FREE,
    CORE_KERN,
    CORE_USER,
    CORE_RESERVED
};

struct addspace;
struct addrspace *proc_getas(void);

struct coremap_entry {
    unsigned length; // 0 for tail pages in kernel allocations
    struct addrspace *as;
    vaddr_t vpn;
    bool pinned;
    // If a frame is being evicted and another thread suddenly decides to free it,
    // pending_free is set. Then the evictor checks for it and if it is set, it frees the thing.
    bool pending_free;
    enum coremap_entry_type status;
};

struct lock *swap_addr_lock;
struct spinlock coremap_lock;

/* Initialize coremap */
void coremap_init(void);

/* Get the coremap pointer */
struct coremap_entry *coremap_get(void);

unsigned coremap_first_free_index(void);

/* 
 * Get the total amount of pages a coremap can hold.
 * Basically a number of pages in the entire system
 */
unsigned int coremap_get_total_pages(void);

/*
 * Return amount of memory (in bytes) used by allocated coremap pages.  If
 * there are ongoing allocations, this value could change after it is returned
 * to the caller. But it should have been correct at some point in time.
 */
unsigned int coremap_used_bytes(void);

/* TLB shootdown handling called from interprocessor_interrupt */
void vm_tlbshootdown(const struct tlbshootdown *);

/* 
 * General physical frame allocation function.
 * Returns a KERNEL virtual address
 */
paddr_t vm_alloc(unsigned npages, enum coremap_entry_type type, vaddr_t vpn, bool locked);
void vm_free(paddr_t addr);
paddr_t vm_copy(paddr_t addr);

/*
 * Steal a frame at paddr_t from its owner and give it to the caller's address space.
 * Must only be called from swap subsystem.
 * Returns true if there was a pending free, so that
 * the swap system can free the bitmap slot and not update the owner's address space.
 */
bool vm_swap_steal(paddr_t paddr, vaddr_t vpn);

/*
 * TLB helper functions
 */
void itlb_write(vaddr_t vaddr, paddr_t paddr);
paddr_t itlb_read(vaddr_t vaddr);
void itlb_flush(void);

////// SWAPPING //////
/* Initializes the swap subsystem */
void swap_init(void);

/* 
 * Evicts a physical frame from memory, writes it to a swap slot and gives the frame to the caller's address space.
 * A VPN is needed in order to properly update the frame.
 * Updates the victim's address space accordingly.
 * Returns a physical frame address of the newly freed frame.
 */
paddr_t swap_evict_some(vaddr_t vpn);
/*
 * Loads a page from a swap slot into some physical frame.
 * The frame is found by this function and its number is returned in frame.
 * If need be, swap_evict_some gets called inside.
 */
int swap_load(unsigned slot, vaddr_t vpn, paddr_t *frame);

/*
 * Frees a slot in the swap map.
 * Does not overwrite the data on the disk, just updates the bitmap.
 */
void swap_free_slot(unsigned slot);

#endif /* _VM_H_ */
