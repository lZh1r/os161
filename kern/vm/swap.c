#include <types.h>
#include <lib.h>
#include <vm.h>
#include <spinlock.h>
#include <addrspace.h>
#include <current.h>
#include <vfs.h>
#include <synch.h>
#include <kern/errno.h>
#include <bitmap.h>
#include <vnode.h>
#include <kern/fcntl.h>
#include <kern/stat.h>
#include <uio.h>
#include <cpu.h>

static struct vnode *swapdisk;
static struct bitmap *swapmap;
static struct lock *swaplock;
struct lock *swap_addr_lock;
static unsigned eviction_cursor;

void
swap_init(void) {
    char path[] = "lhd0raw:";
    int result = vfs_open(path, O_RDWR, 0, &swapdisk);
    if (result) {
        panic("swap disk open failed\n");
    }

    struct stat stat;
    VOP_STAT(swapdisk, &stat);

    size_t swap_pages = stat.st_size / PAGE_SIZE;
    eviction_cursor = coremap_first_free_index();

    swapmap = bitmap_create(swap_pages);
    if (swapmap == NULL) {
        panic("swap bitmap allocation failed\n");
    }

    swaplock = lock_create("swap lock");
    if (swaplock == NULL) {
        panic("swap lock creation failed\n");
    }

    swap_addr_lock = lock_create("swap addr lock");
    if (swap_addr_lock == NULL) {
        panic("swap addr lock creation failed\n");
    }
}

paddr_t
swap_evict_some(vaddr_t curvpn) {
    KASSERT(curcpu->c_spinlocks == 0);
    KASSERT(!curthread->t_in_interrupt);
    KASSERT(lock_do_i_hold(swap_addr_lock));
    unsigned slot;
    struct uio uio;
    struct iovec iov;
    int result = 0;

    lock_acquire(swaplock);
    result = bitmap_alloc(swapmap, &slot);
    lock_release(swaplock);
    if (result) {
        kprintf("no space in the swapmap left\n");
        return 0;
    }

    // get the target owner's address space reference to update it later
    struct addrspace *as;
    vaddr_t vpn;
    paddr_t frame;

    // a bit nasty tbh, but the coremap cannot access any of the struct addrspace fields, so I gotta do it here
    struct coremap_entry *entry;
    struct coremap_entry *coremap = coremap_get();

    spinlock_acquire(&coremap_lock);

    // find a suitable target
    for (int i = 0; i < 1; i++) {
        bool success = false;
        unsigned start = eviction_cursor;
        while (eviction_cursor < coremap_get_total_pages()) {
            entry = &coremap[eviction_cursor];
            eviction_cursor++;
            if (entry->status == CORE_USER && !entry->pinned) {
                if (entry->as->destroying) {
                    continue;
                }
                as = entry->as;
                as->refcount++;
                vpn = entry->vpn;
                frame = (eviction_cursor - 1) * PAGE_SIZE;
                success = true;
                entry->pinned = true;
                break;
            }
        }

        if (success) {
            break;
        }

        eviction_cursor = coremap_first_free_index();

        while (eviction_cursor < start) {
            entry = &coremap[eviction_cursor];
            eviction_cursor++;
            if (entry->status == CORE_USER && !entry->pinned) {
                if (entry->as->destroying) {
                    continue;
                }
                as = entry->as;
                as->refcount++;
                vpn = entry->vpn;
                frame = (eviction_cursor - 1) * PAGE_SIZE;
                success = true;
                entry->pinned = true;
                break;
            }
        }

        if (!success) {
            result = ENOMEM;
        }
    }

    if (result) {
        as->refcount--;
        entry->pinned = false;
        entry->pending_free = false;
        spinlock_release(&coremap_lock);
        return 0;
    }

    spinlock_release(&coremap_lock);

    // the order of locks is important and it will probably lead to some deadlocks, but hopefully not
    if (proc_getas() != as) {
        lock_acquire(as->lock);
    }

    // update owner's page table
    pte_t *pte = &as->page_dir->entries[PT_DIR(vpn)]->entries[PT_TABLE(vpn)];
    pte_t old_pte = *pte;
    pt_evict(pte, slot);

    // do the IO
    uio_kinit(&iov, &uio, (void *)PADDR_TO_KVADDR(frame), PAGE_SIZE, slot * PAGE_SIZE, UIO_WRITE);

    result = VOP_WRITE(swapdisk, &uio);

    if (result || uio.uio_resid) {
        as->refcount--;
        spinlock_acquire(&coremap_lock);
        entry->pinned = false;
        entry->pending_free = false;
        spinlock_release(&coremap_lock);
        *pte = old_pte;
        if (proc_getas() != as) {
            lock_release(as->lock);
        }
        return 0;
    }

    if (vm_swap_steal(frame, curvpn)) {
        // the frame was freed while we were doing disk IO, so we gotta mark the disk slot as free as well
        swap_free_slot(slot);
    }

    if (proc_getas() != as) {
        lock_release(as->lock);
    }

    as->refcount--;

    return frame;
}

int
swap_load(unsigned slot, vaddr_t vpn, paddr_t *frame) {
    KASSERT(frame);
    struct uio uio;
    struct iovec iov;
    int result = 0;
    
    lock_acquire(swaplock);
    if (!bitmap_isset(swapmap, slot)) {
        lock_release(swaplock);
        return EINVAL;
    }
    lock_release(swaplock);

    *frame = vm_alloc(1, CORE_USER, vpn, false);
    if (!*frame) {
        *frame = swap_evict_some(vpn);
        if (!*frame) {
            return ENOMEM;
        }
    }

    uio_kinit(&iov, &uio, (void *)PADDR_TO_KVADDR(*frame), PAGE_SIZE, slot * PAGE_SIZE, UIO_READ);
    result = VOP_READ(swapdisk, &uio);
    if (result) {
        return result;
    }

    if (uio.uio_resid) {
        return EIO;
    }
    swap_free_slot(slot);

    return 0;
}

void
swap_free_slot(unsigned slot) {
    lock_acquire(swaplock);
    bitmap_unmark(swapmap, slot);
    lock_release(swaplock);
}
