/*
 * Copyright (c) 2013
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

/*
 * Process support.
 *
 * There is (intentionally) not much here; you will need to add stuff
 * and maybe change around what's already present.
 *
 * p_lock is intended to be held when manipulating the pointers in the
 * proc structure, not while doing any significant work with the
 * things they point to. Rearrange this (and/or change it to be a
 * regular lock) as needed.
 *
 * Unless you're implementing multithreaded user processes, the only
 * process that will have more than one thread is the kernel process.
 */

#define PROC_INLINE

#include <types.h>
#include <spl.h>
#include <proc.h>
#include <current.h>
#include <addrspace.h>
#include <vnode.h>
#include <kern/errno.h>
#include <kern/fcntl.h>
#include <kern/wait.h>

/*
 * The process for the kernel; this holds all the kernel-only threads.
 */
struct proc *kproc;

/*
 * The process which reaps all of the orphans.
 */
struct proc *reaper;

/*
 * The table for getting processes by their id
 */
struct proc_array *proc_table;

struct rwlock *proc_table_lock;


/*
 * Get a free process id in the process table
 * If there is no free id in the table returns -1
 */
pid_t
proc_get_free_id() {
    pid_t result;
    rwlock_acquire_read(proc_table_lock);
    unsigned amount = proc_array_num(proc_table);
    result = -1;
    for (unsigned i = 0; i < amount; i++) {
        if (proc_array_get(proc_table, i) == NULL) {
            result = (pid_t) i;
            break;
        }
    }
    rwlock_release_read(proc_table_lock);
    return result;
}

/*
 * Returns the amount of processes in the system
 */
unsigned
proc_get_proc_amount() {
    unsigned result;
    rwlock_acquire_read(proc_table_lock);
    result = proc_array_num(proc_table);
    rwlock_release_read(proc_table_lock);
    return result;
}

/*
 * Returns the amount of children a process has
 */
unsigned
proc_get_child_amount(struct proc *proc) {
    unsigned val;
    KASSERT(proc != NULL);
    lock_acquire(proc->p_sleeplock);
    val = proc_array_num(proc->p_children);
    lock_release(proc->p_sleeplock);
    return val;
}

/*
 *
 */
struct proc *
proc_get_by_id(pid_t pid) {
    struct proc *retval;
    KASSERT(pid > 0);
    if (proc_get_proc_amount() <= (unsigned) pid) {
        return NULL;
    }
    rwlock_acquire_read(proc_table_lock);
    retval = proc_array_get(proc_table, (unsigned) pid);
    rwlock_release_read(proc_table_lock);
    return retval;
}

/*
 * Release an id to make it usable for new processes.
 */
static
void
proc_release_id(pid_t id) {
    int index = id;

    rwlock_acquire_write(proc_table_lock);

    unsigned length = proc_array_num(proc_table);

    if ((unsigned) id == length - 1) {
        struct proc *value;
        do {
            proc_array_remove(proc_table, (unsigned) index);
            index--;
            if (index < 0) {
                break;
            }
            
        } while ((value = proc_array_get(proc_table, index)) == NULL);
    } else {
        proc_array_set(proc_table, index, NULL);
    }

    rwlock_release_write(proc_table_lock);
}

/*
 * Create a proc structure.
 */
struct proc *
proc_create(const char *name)
{
	struct proc *proc;

	proc = kmalloc(sizeof(*proc));
	if (proc == NULL) {
		return NULL;
	}
	proc->p_name = kstrdup(name);
	if (proc->p_name == NULL) {
		kfree(proc);
		return NULL;
	}

    // maybe change the name later but thats only for debugging anyway
    proc->p_sleeplock = lock_create(name);
    if (proc->p_sleeplock == NULL) {
		kfree(proc->p_name);
		kfree(proc);
        return NULL;
    }

    // maybe change the name later but thats only for debugging anyway
    proc->p_cv = cv_create(name);
    if (proc->p_cv == NULL) {
        lock_destroy(proc->p_sleeplock);
		kfree(proc->p_name);
		kfree(proc);
        return NULL;
    }

    proc->p_children = proc_array_create();
    if (proc->p_children == NULL) {
        cv_destroy(proc->p_cv);
        lock_destroy(proc->p_sleeplock);
		kfree(proc->p_name);
		kfree(proc);
        return NULL;
    }
    proc_array_init(proc->p_children);

    proc->p_fdtable = openfile_array_create();
    if (proc->p_fdtable == NULL) {
        proc_array_cleanup(proc->p_children);
        proc_array_destroy(proc->p_children);
        cv_destroy(proc->p_cv);
        lock_destroy(proc->p_sleeplock);
		kfree(proc->p_name);
		kfree(proc);
        return NULL;
    }
    openfile_array_init(proc->p_fdtable);

	proc->p_numthreads = 0;
	spinlock_init(&proc->p_lock);

	/* VM fields */
	proc->p_addrspace = NULL;

	/* VFS fields */
	proc->p_cwd = NULL;

    /* Parent stuff */
    if (curthread == NULL) {
        // kernel proc
        proc->p_parent = NULL;
    } else {
        lock_acquire(curproc->p_sleeplock);

        proc->p_parent = curthread->t_proc;
        KASSERT(proc->p_parent != NULL);
        proc_array_add(curproc->p_children, proc, NULL);

        lock_release(curproc->p_sleeplock);
    }

    proc->p_exitcode = _MKWAIT_EXIT(0);
    proc->p_status = PROC_ACTIVE;
    pid_t new_id = proc_get_free_id();
    
    // resolve the process id and set the process table entry
    rwlock_acquire_write(proc_table_lock);

    if (new_id == -1) {
        unsigned ret;
        proc_array_add(proc_table, proc, &ret);
        new_id = (pid_t) ret;
    } else {
        proc_array_set(proc_table, new_id, proc);
    }

    proc->p_id = new_id;

    rwlock_release_write(proc_table_lock);

	return proc;
}

/*
 * Destroy a proc structure.
 *
 * Note: nothing currently calls this. Your wait/exit code will
 * probably want to do so.
 */
void
proc_destroy(struct proc *proc)
{
	/*
	 * You probably want to destroy and null out much of the
	 * process (particularly the address space) at exit time if
	 * your wait/exit design calls for the process structure to
	 * hang around beyond process exit. Some wait/exit designs
	 * do, some don't.
	 */

	KASSERT(proc != NULL);
	KASSERT(proc != kproc);
    KASSERT(proc->p_status == PROC_DESTROY);

	/*
	 * We don't take p_lock in here because we must have the only
	 * reference to this structure. (Otherwise it would be
	 * incorrect to destroy it.)
	 */

	/* VFS fields */
	if (proc->p_cwd) {
		VOP_DECREF(proc->p_cwd);
		proc->p_cwd = NULL;
	}

	/* VM fields */
	if (proc->p_addrspace) {
		/*
		 * If p is the current process, remove it safely from
		 * p_addrspace before destroying it. This makes sure
		 * we don't try to activate the address space while
		 * it's being destroyed.
		 *
		 * Also explicitly deactivate, because setting the
		 * address space to NULL won't necessarily do that.
		 *
		 * (When the address space is NULL, it means the
		 * process is kernel-only; in that case it is normally
		 * ok if the MMU and MMU- related data structures
		 * still refer to the address space of the last
		 * process that had one. Then you save work if that
		 * process is the next one to run, which isn't
		 * uncommon. However, here we're going to destroy the
		 * address space, so we need to make sure that nothing
		 * in the VM system still refers to it.)
		 *
		 * The call to as_deactivate() must come after we
		 * clear the address space, or a timer interrupt might
		 * reactivate the old address space again behind our
		 * back.
		 *
		 * If p is not the current process, still remove it
		 * from p_addrspace before destroying it as a
		 * precaution. Note that if p is not the current
		 * process, in order to be here p must either have
		 * never run (e.g. cleaning up after fork failed) or
		 * have finished running and exited. It is quite
		 * incorrect to destroy the proc structure of some
		 * random other process while it's still running...
		 */
		struct addrspace *as;

		if (proc == curproc) {
			as = proc_setas(NULL);
			as_deactivate();
		}
		else {
			as = proc->p_addrspace;
			proc->p_addrspace = NULL;
		}
		as_destroy(as);
	}

	KASSERT(proc->p_numthreads == 0);
	spinlock_cleanup(&proc->p_lock);

    proc_free_fdtable(proc);
    proc_array_cleanup(proc->p_children);
    proc_array_destroy(proc->p_children);
    openfile_array_cleanup(proc->p_fdtable);
    openfile_array_destroy(proc->p_fdtable);
    lock_destroy(proc->p_sleeplock);
    cv_destroy(proc->p_cv);
	kfree(proc->p_name);
	kfree(proc);
}

/*
 * Create the process structure for the kernel.
 */
struct proc *
proc_bootstrap(void)
{
    proc_table = proc_array_create();

    if (proc_table == NULL) {
        panic("failed to create proc_table");
    }

    proc_array_init(proc_table);

    proc_table_lock = rwlock_create("[process table lock]");
    if (proc_table_lock == NULL) {
        panic("rwlock_create for proc_table_lock failed\n");
    }

	kproc = proc_create("[kernel]");
	if (kproc == NULL) {
		panic("proc_create for kproc failed\n");
	}

    reaper = proc_create("[reaper]");
    if (reaper == NULL) {
        panic("proc_create for reaper failed\n");
    }

    return reaper;
}

/*
 * Create a fresh proc for use by runprogram.
 *
 * It will have no address space and will inherit the current
 * process's (that is, the kernel menu's) current directory.
 */
struct proc *
proc_create_runprogram(const char *name)
{
	struct proc *newproc;

	newproc = proc_create(name);
	if (newproc == NULL) {
		return NULL;
	}

	/* VM fields */

	newproc->p_addrspace = NULL;

	/* VFS fields */

    /* file descriptors init */
    int result;
    char in_path[] = "con:";
    char out_path[] = "con:";
    char err_path[] = "con:";
    if ((result = proc_open(newproc, in_path, O_RDONLY, 0, NULL))) {
        newproc->p_status = PROC_DESTROY;
        proc_destroy(newproc);
        return NULL;
    } // stdin
    if ((result = proc_open(newproc, out_path, O_WRONLY, 0, NULL))) {
        newproc->p_status = PROC_DESTROY;
        proc_destroy(newproc);
        return NULL;
    } // stdout
    if ((result = proc_open(newproc, err_path, O_WRONLY, 0, NULL))) {
        newproc->p_status = PROC_DESTROY;
        proc_destroy(newproc);
        return NULL;
    } // sterr

	/*
	 * Lock the current process to copy its current directory.
	 * (We don't need to lock the new process, though, as we have
	 * the only reference to it.)
	 */
	spinlock_acquire(&curproc->p_lock);
	if (curproc->p_cwd != NULL) {
		VOP_INCREF(curproc->p_cwd);
		newproc->p_cwd = curproc->p_cwd;
	}
	spinlock_release(&curproc->p_lock);

	return newproc;
}

/*
 * Add a thread to a process. Either the thread or the process might
 * or might not be current.
 *
 * Turn off interrupts on the local cpu while changing t_proc, in
 * case it's current, to protect against the as_activate call in
 * the timer interrupt context switch, and any other implicit uses
 * of "curproc".
 */
int
proc_addthread(struct proc *proc, struct thread *t)
{
	int spl;

	KASSERT(t->t_proc == NULL);

	spinlock_acquire(&proc->p_lock);
	proc->p_numthreads++;
	spinlock_release(&proc->p_lock);

	spl = splhigh();
	t->t_proc = proc;
	splx(spl);

	return 0;
}

/*
 * Remove a thread from its process. Either the thread or the process
 * might or might not be current.
 *
 * Turn off interrupts on the local cpu while changing t_proc, in
 * case it's current, to protect against the as_activate call in
 * the timer interrupt context switch, and any other implicit uses
 * of "curproc".
 */
void
proc_remthread(struct thread *t)
{
	struct proc *proc;
	int spl;

	proc = t->t_proc;
	KASSERT(proc != NULL);

	spinlock_acquire(&proc->p_lock);
	KASSERT(proc->p_numthreads > 0);
	proc->p_numthreads--;
	spinlock_release(&proc->p_lock);

	spl = splhigh();
	t->t_proc = NULL;
	splx(spl);
}

/*
 * Fetch the address space of (the current) process.
 *
 * Caution: address spaces aren't refcounted. If you implement
 * multithreaded processes, make sure to set up a refcount scheme or
 * some other method to make this safe. Otherwise the returned address
 * space might disappear under you.
 */
struct addrspace *
proc_getas(void)
{
	struct addrspace *as;
	struct proc *proc = curproc;

	if (proc == NULL) {
		return NULL;
	}

	spinlock_acquire(&proc->p_lock);
	as = proc->p_addrspace;
	spinlock_release(&proc->p_lock);
	return as;
}

/*
 * Change the address space of (the current) process. Return the old
 * one for later restoration or disposal.
 */
struct addrspace *
proc_setas(struct addrspace *newas)
{
	struct addrspace *oldas;
	struct proc *proc = curproc;

	KASSERT(proc != NULL);

	spinlock_acquire(&proc->p_lock);
	oldas = proc->p_addrspace;
	proc->p_addrspace = newas;
	spinlock_release(&proc->p_lock);
	return oldas;
}

/*
 * Wait for another process to exit.
 * Returns the exitcode of the proc or -1 on failure.
 * If nohang is true and proc is still executing -2 is returned.
 */
int
proc_wait(struct proc *proc, bool nohang)
{
    int code;
    pid_t exit_pid;

    KASSERT(proc != NULL);
    // only a parent can wait for its child
    KASSERT(proc->p_parent == curthread->t_proc);
    KASSERT(curproc != NULL);

    struct lock *child_lock = proc->p_sleeplock;
    lock_acquire(child_lock);

    while(proc->p_status != PROC_EXIT) {
        if (nohang) {
            lock_release(child_lock);
            return -2;
        }
        cv_wait(proc->p_cv, child_lock);
    }
    proc->p_status = PROC_DESTROY;
    code = proc->p_exitcode;
    exit_pid = proc->p_id;

    lock_release(child_lock);

    proc_destroy(proc);

    // parent bookkeeping
    if (!nohang) {
        lock_acquire(curproc->p_sleeplock);
    }
    
    struct proc *holder;
    unsigned index = 0;
    unsigned child_amount = proc_array_num(curproc->p_children);
    KASSERT(child_amount > 0);
    // no checking since this should crash
    // if for some mysterious reason the process we are waiting for considered current process its parent,
    // while the latter does not have it in its child list
    while ((holder = proc_array_get(curproc->p_children, index)) != proc) {
        index++;
        if (index >= child_amount) {
            panic("child not found\n");
            break;
        }
    }
    proc_array_remove(curproc->p_children, index);

    if (!nohang) {
        lock_release(curproc->p_sleeplock);
    }

    proc_release_id(exit_pid);

    return code;
}

/*
 * Exit with an exit code, abandoning all of the children (they will get adopted by the reaper process)
 */
// does not return
void
proc_exit(int exitcode) {
    KASSERT(curproc != kproc);

    lock_acquire(curproc->p_sleeplock);
    curproc->p_status = PROC_EXIT;
    curproc->p_exitcode = _MKWAIT_EXIT(exitcode);

    unsigned child_amount = proc_array_num(curproc->p_children);
    if (child_amount > 0) {
        for (unsigned i = child_amount; i > 0; i--) {
            struct proc *p = proc_array_get(curproc->p_children, i - 1);
            lock_acquire(p->p_sleeplock);
            p->p_parent = reaper;
            lock_release(p->p_sleeplock);

            lock_acquire(reaper->p_sleeplock);
            proc_array_add(reaper->p_children, p, NULL);
            lock_release(reaper->p_sleeplock);

            proc_array_remove(curproc->p_children, i - 1);
        }
    }

    struct proc *p = curproc;
    proc_remthread(curthread);
    cv_signal(p->p_cv, p->p_sleeplock);

    if (child_amount > 0) {
        lock_acquire(reaper->p_sleeplock);
        cv_signal(reaper->p_cv, reaper->p_sleeplock);
        lock_release(reaper->p_sleeplock);
    }

    lock_release(p->p_sleeplock);

    thread_exit();
    panic("THE ZOMBIES ATE YOUR BRAINS!");
}

/*
 * Create a copy of the current process with a new id and some other stuff.
 */
struct proc *
proc_fork(struct trapframe *tf) {
    struct proc *new_proc;
    new_proc = proc_create("user process");
    if (new_proc == NULL) {
        return NULL;
    }
    struct addrspace *as = NULL;
    if (as_copy(proc_getas(), &as)) {
        new_proc->p_status = PROC_DESTROY;
        proc_destroy(new_proc);
        return NULL;
    }

    new_proc->p_addrspace = as;
    
    lock_acquire(curproc->p_sleeplock);
    unsigned len = openfile_array_num(curproc->p_fdtable);
    for (unsigned i = 0; i < len; i++) {
        struct openfile *of = openfile_array_get(curproc->p_fdtable, i);
        of_incref(of);
        openfile_array_add(new_proc->p_fdtable, of, NULL);
    }
    lock_release(curproc->p_sleeplock);

	spinlock_acquire(&curproc->p_lock);
	if (curproc->p_cwd != NULL) {
		VOP_INCREF(curproc->p_cwd);
		new_proc->p_cwd = curproc->p_cwd;
	}
	spinlock_release(&curproc->p_lock);

    int result = thread_fork("user thread", new_proc, enter_forked_process, tf, 0);
    if (result) {
        new_proc->p_status = PROC_DESTROY;
        proc_destroy(new_proc);
        return NULL;
    }

    return new_proc;
}

