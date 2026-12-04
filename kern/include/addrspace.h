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

#ifndef _ADDRSPACE_H_
#define _ADDRSPACE_H_

/*
 * Address space structure and operations.
 */


#include <vm.h>
#include "opt-dumbvm.h"

struct vnode;

#define PT_SIZE 1024
#define VM_STACK_PAGES 256

#define VM_REG_READ 0x01
#define VM_REG_WRITE 0x02
#define VM_REG_EXECUTE 0x04
#define VM_REG_STATIC 0x08

#define PT_MASK 0x3FF
#define PT_DIR(addr)((addr >> 22) & PT_MASK)
#define PT_TABLE(addr)((addr >> 12) & PT_MASK)
#define PT_OFFSET(addr)(addr & 0xFFF)

#define PTE_TO_PADDR(pte)(pte & (~0xFFF))
#define PTE_TO_SLOT(pte)(PTE_TO_PADDR(pte) >> 12)
#define PTE_RESIDENT 0x1
#define PTE_SWAPPED 0x2

/*
 *  Page table entry.
 *  A 4 byte word for convenience sake, as this way a page table neatly fits onto a single page.
 *  Bits 31 - 12 are the physical address of the page, while the rest is for flags and stuff.
 *  The other 12 bits: 000000000sr
 *  r - resident.
 *  s - swapped out.
 */
typedef uint32_t pte_t;

struct page_directory {
    struct page_table *entries[PT_SIZE];
};

struct page_table {
    pte_t entries[PT_SIZE];
};

struct vm_region {
    vaddr_t start;
    vaddr_t end;
    /*
     * Flags show access mode, whether the region is static or not and probably more.
     * 0000srwx 
     * s - static (cannot be resized)
     * r - read
     * w - write
     * x - execute
     * */
    uint8_t flags;  
    struct vm_region *next;
};

/*
 * Address space - data structure associated with the virtual memory
 * space of a process.
 *
 * You write this.
 */

struct addrspace {
#if OPT_DUMBVM
        vaddr_t as_vbase1;
        paddr_t as_pbase1;
        size_t as_npages1;
        vaddr_t as_vbase2;
        paddr_t as_pbase2;
        size_t as_npages2;
        paddr_t as_stackpbase;
#else
        /* Put stuff here for your VM system */
        struct lock *lock;
        struct page_directory *page_dir;
        struct vm_region *regions;
        /* condition variable for refcount. Protected by coremap lock */
        struct cv *cv;
        unsigned refcount;
        bool destroying;

        vaddr_t heap_start;
        vaddr_t heap_end;
#endif
};

/*
 * Functions in addrspace.c:
 *
 *    as_create - create a new empty address space. You need to make
 *                sure this gets called in all the right places. You
 *                may find you want to change the argument list. May
 *                return NULL on out-of-memory error.
 *
 *    as_copy   - create a new address space that is an exact copy of
 *                an old one. Probably calls as_create to get a new
 *                empty address space and fill it in, but that's up to
 *                you.
 *
 *    as_activate - make curproc's address space the one currently
 *                "seen" by the processor.
 *
 *    as_deactivate - unload curproc's address space so it isn't
 *                currently "seen" by the processor. This is used to
 *                avoid potentially "seeing" it while it's being
 *                destroyed.
 *
 *    as_destroy - dispose of an address space. You may need to change
 *                the way this works if implementing user-level threads.
 *
 *    as_define_region - set up a region of memory within the address
 *                space.
 *
 *    as_prepare_load - this is called before actually loading from an
 *                executable into the address space.
 *
 *    as_complete_load - this is called when loading from an executable
 *                is complete.
 *
 *    as_define_stack - set up the stack region in the address space.
 *                (Normally called *after* as_complete_load().) Hands
 *                back the initial stack pointer for the new process.
 *
 * Note that when using dumbvm, addrspace.c is not used and these
 * functions are found in dumbvm.c.
 */

struct addrspace *as_create(void);
int               as_copy(struct addrspace *src, struct addrspace **ret);
void              as_activate(void);
void              as_deactivate(void);
void              as_destroy(struct addrspace *);

int               as_define_region(struct addrspace *as,
                                   vaddr_t vaddr, size_t sz,
                                   int readable,
                                   int writeable,
                                   int executable);
int               as_prepare_load(struct addrspace *as);
int               as_complete_load(struct addrspace *as);
int               as_define_stack(struct addrspace *as, vaddr_t *initstackptr);


/*
 * Functions in loadelf.c
 *    load_elf - load an ELF user program executable into the current
 *               address space. Returns the entry point (initial PC)
 *               in the space pointed to by ENTRYPOINT.
 */

int load_elf(struct vnode *v, vaddr_t *entrypoint);


/*
 * Page table functions.
 * Intended to be called while holding the address space lock.
 */

/* 
 * Lookup a page table entry based on a virtual address addr. 
 * Called before vm_alloc to setup virtual pages.
 */
int pt_upsert(struct addrspace *as, vaddr_t addr, pte_t **ret);
/* 
 * Set the pte corresponding to virtual address addr to link to physical frame at frame_addr.
 * Target pte has to exist at this point in time.
 */
void pt_map(pte_t *pte, paddr_t frame_addr);
/*
 * Mark the virtual page as not resident and return its backing physical address.
 */
paddr_t pt_unmap(pte_t *pte);

/*
 * Mark a virtual page as being evicted.
 */
void pt_evict(pte_t *pte, unsigned slot);

/*
 * Get a vm region at address addr if any.
 * The caller should be holding the address space lock.
 */
struct vm_region *as_probe(struct addrspace *as, vaddr_t addr);


#endif /* _ADDRSPACE_H_ */
