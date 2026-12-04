#include <types.h>
#include <lib.h>
#include <vm.h>
#include <synch.h>
#include <kern/errno.h>

static struct coremap_entry *coremap;
static unsigned total_pages = 0;
static volatile unsigned int used_pages;
struct spinlock coremap_lock;
static unsigned first_free_index;

static
unsigned
paddr_to_index(paddr_t paddr) {
    return paddr / PAGE_SIZE;
}

/* 
 * Convert a kernel virtual address to a physical one.
 * Only works with directly mapped addresses, i.e. from MIPS_KSEG0
 */
static
paddr_t
kvaddr_to_paddr(vaddr_t addr) {
    KASSERT(addr >= MIPS_KSEG0);
    KASSERT(addr < MIPS_KSEG1);

    return (paddr_t)(addr - MIPS_KSEG0);
}

void
coremap_init(void) {
    /* get the total amount of memory */
    paddr_t ramsize = ram_getsize();
    /* calculate how much space we need for the core map */
    total_pages = (size_t)(ramsize / PAGE_SIZE);
    size_t total_size = total_pages * sizeof(struct coremap_entry);
    size_t pages_needed = (total_size + PAGE_SIZE - 1) / PAGE_SIZE;

    /* now steal enough memory to allocate everything */
    paddr_t pcoremap = ram_stealmem(pages_needed);
    KASSERT(pcoremap != 0);
    coremap = (struct coremap_entry *)PADDR_TO_KVADDR(pcoremap);

    paddr_t firstfree = ram_getfirstfree();

    /* initialize the coremap entries */
    for (unsigned long i = 0; i < total_pages; i++) {
        struct coremap_entry *entry = &coremap[i];
        if (i * PAGE_SIZE < firstfree) {
            entry->length = 1;
            entry->status = CORE_RESERVED;
        } else {
            entry->length = 1;
            entry->status = CORE_FREE;
        }
    }

    /* initialize the rest of the stuff */
    first_free_index = paddr_to_index(firstfree);
    used_pages = first_free_index;
    spinlock_init(&coremap_lock);
}

struct coremap_entry *
coremap_get(void) {
    return coremap;
}

unsigned int
coremap_get_total_pages(void) {
    return total_pages;
}

unsigned int
coremap_used_bytes(void) {
    return used_pages * PAGE_SIZE;
}

unsigned int
coremap_first_free_index(void) {
    return first_free_index;
}

paddr_t
vm_alloc(unsigned npages, enum coremap_entry_type type, vaddr_t vpn, bool locked) {
    if (!total_pages) {
        return ram_stealmem(npages);
    }

    if (!locked) {
        spinlock_acquire(&coremap_lock);
    }

    if (npages > total_pages || (npages + used_pages) > total_pages) {
        if (!locked) {
            spinlock_release(&coremap_lock);
        }
        return 0;
    }
    
    struct addrspace *as = proc_getas();

    paddr_t result = 0;

    for (unsigned i = first_free_index; i <= total_pages - npages; i++) {
        struct coremap_entry *entry = &coremap[i];
        if (entry->status != CORE_FREE) {
            continue;
        }
        if (npages == 1) {
            used_pages++;
            entry->status = type;
            entry->length = 1;
            entry->as = as;
            entry->vpn = vpn;
            result = i * PAGE_SIZE;
            break;
        } else {
            int bad = 0;
            for (unsigned u = 1; u < npages; u++) {
                struct coremap_entry *subject = &coremap[i + u];
                if (subject->status != CORE_FREE) {
                    bad = 1;
                    break;
                }
            }

            if (bad) {
                continue;
            }

            result = i * PAGE_SIZE;
            entry->status = type;
            entry->length = npages;
            entry->as = as;
            entry->vpn = vpn;
            used_pages += npages;
            for (unsigned u = 1; u < npages; u++) {
                entry = &coremap[i + u];
                entry->status = type;
                entry->length = 0; // means that this is a tail
                entry->as = as;
                entry->vpn = vpn;
            }
            break;
        }
    }
    if (!locked) {
        spinlock_release(&coremap_lock);
    }
    
    if (result) {
        bzero((void *)PADDR_TO_KVADDR(result), npages * PAGE_SIZE);
    }

    return result;
}

void
vm_free(paddr_t addr) {
    unsigned index = paddr_to_index(addr);

    /* free the pages */
    spinlock_acquire(&coremap_lock);
    KASSERT(coremap[index].status != CORE_FREE);
    if (coremap[index].length > 1) {
        unsigned length = coremap[index].length;
        KASSERT(length != 0);
        for (unsigned i = 0; i < length; i++) {
            struct coremap_entry *entry = &coremap[index + i];
            if (i > 0) {
                // check that the invariant holds
                KASSERT(entry->length == 0);
            }
            entry->status = CORE_FREE;
            entry->length = 1;
        }
        used_pages -= length;
    } else if (coremap[index].length == 1) {
        if (coremap[index].pinned) {
            coremap[index].pending_free = 1;
        } else {
            coremap[index].status = CORE_FREE;
            used_pages--;
        }
    }
    spinlock_release(&coremap_lock);
}

bool
vm_swap_steal(paddr_t paddr, vaddr_t vpn) {
    bool result;
    unsigned index = paddr_to_index(paddr);

    // should be holding swap_addr_lock

    spinlock_acquire(&coremap_lock);
    struct coremap_entry entry = coremap[index];
    KASSERT(entry.status == CORE_USER);
    KASSERT(entry.length == 1);

    if (entry.pending_free) {
        result = true;
    } else {
        result = false;
    }
    entry.pinned = false;
    entry.pending_free = false;
    entry.as = proc_getas();
    entry.vpn = vpn;
    bzero((void *)PADDR_TO_KVADDR(paddr), PAGE_SIZE);

    spinlock_release(&coremap_lock);
    return result;
}

paddr_t
vm_copy(paddr_t addr) {
    unsigned index = paddr_to_index(addr);
    spinlock_acquire(&coremap_lock);
    struct coremap_entry entry = coremap[index];
    paddr_t result = vm_alloc(entry.length, entry.status, entry.vpn, true);
    if (result) {
        memcpy((void *)PADDR_TO_KVADDR(result), (void *)PADDR_TO_KVADDR(addr), entry.length * PAGE_SIZE);
    }
    spinlock_release(&coremap_lock);
    return result;
}

vaddr_t
alloc_kpages(unsigned npages) {
    paddr_t result = vm_alloc(npages, CORE_KERN, 0, false);
    if (result) {
        return PADDR_TO_KVADDR(result);
    }
    return result;
}

void
free_kpages(vaddr_t addr) {
    paddr_t paddr = kvaddr_to_paddr(addr);
    vm_free(paddr);
}


