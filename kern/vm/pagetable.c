#include <types.h>
#include <lib.h>
#include <vm.h>
#include <spinlock.h>
#include <addrspace.h>
#include <current.h>
#include <kern/errno.h>

int 
pt_upsert(struct addrspace *as, vaddr_t addr, pte_t **ret) {
    KASSERT(as != NULL);
    KASSERT(ret != NULL);
    struct page_directory *pdir = as->page_dir;
    int dir_index = PT_DIR(addr);
    int table_index = PT_TABLE(addr);

    struct page_table *pt = pdir->entries[dir_index];
    if (pt == NULL) {
        pt = kmalloc(sizeof(struct page_table));
        if (pt == NULL) {
            return ENOMEM;
        }
        bzero(pt, sizeof(struct page_table));
        pdir->entries[dir_index] = pt;
    }

    *ret = &pt->entries[table_index];
    
    return 0;
}

void
pt_map(pte_t *pte, paddr_t frame_addr) {
    KASSERT(pte != NULL);
    KASSERT(frame_addr % PAGE_SIZE == 0);
    *pte = frame_addr;
    *pte |= PTE_RESIDENT;
    *pte &= ~PTE_SWAPPED;
}

paddr_t
pt_unmap(pte_t *pte) {
    KASSERT(pte != NULL);
    if (*pte & PTE_RESIDENT) {
        paddr_t result = PTE_TO_PADDR(*pte); 
        *pte = 0;
        return result;
    }

    if (*pte & PTE_SWAPPED) {
        swap_free_slot(PTE_TO_SLOT(*pte));
        *pte = 0;
        return 0;
    }
    // maybe some handling is needed
    *pte = 0;   
    return 0;
}

void
pt_evict(pte_t *pte, unsigned slot) {
    KASSERT(pte != NULL);
    *pte = slot << 12;
    *pte &= ~PTE_RESIDENT;
    *pte |= PTE_SWAPPED;
}
