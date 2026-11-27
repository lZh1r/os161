#include <types.h>
#include <lib.h>
#include <vm.h>
#include <addrspace.h>
#include <kern/errno.h>
#include <syscall.h>
#include <proc.h>

int
sys_sbrk(intptr_t amount, void **ret) {
    struct addrspace *as = proc_getas();
    int result = 0;
    KASSERT(as != NULL);

    lock_acquire(as->lock);
    
    size_t delta = amount >= 0 ? amount : amount * -1;
    size_t heapsize = as->heap_end - as->heap_start;

    if ((amount % PAGE_SIZE != 0) || (heapsize < delta && amount < 0)) {
        result = EINVAL;
        goto end;
    }

    struct vm_region *heap = as_probe(as,as->heap_start);
    KASSERT(heap);
    
    struct vm_region *reg = as_probe(as, as->heap_end + amount);
    if (reg && reg != heap) {
        result = ENOMEM;
        goto end;
    }

    *ret = (void *)as->heap_end;

    heap->end += amount;
    as->heap_end += amount;
    if (amount < 0) {
        for (uint32_t i = 0; i * PAGE_SIZE < delta; i++) {
            pte_t *pte;
            if (pt_upsert(as, heap->end + i * PAGE_SIZE, &pte)) {
                result = ENOMEM;
                goto end;
            }
            paddr_t frame = pt_unmap(pte);
            if (frame) {
                vm_free(frame);
            }
        }
        itlb_flush();
    }
    
    KASSERT(as->heap_end % PAGE_SIZE == 0);
end:
    lock_release(as->lock);
    return result;
}
