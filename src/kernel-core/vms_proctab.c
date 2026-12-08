// SPDX-License-Identifier: GPL-2.0
/*
 * vms_proctab.c - Executive-resident process table (vms-8019)
 *
 * On OpenVMS the process name is not a property a process keeps to
 * itself: it lives in the executive's process database. $SETPRN writes
 * it there, $GETJPI resolves a process by it, and SHOW SYSTEM
 * enumerates the database. That shared residency is the entire meaning
 * of a VMS process name -- a name only this process can see is not a
 * process name at all.
 *
 * This file gives OVMX the same property. The name is stored in
 * struct vms_proc, which lives in kernel memory and is keyed by the
 * Linux thread-group id (getpid(2)). Because execve() does not change
 * it, the name survives image activation with no userspace carrier of
 * any kind; because it is the group id and not a thread id, every
 * thread of the image sees the same name (vms-9fc round 2).
 *
 * Scoping follows VMS: a process name is unique within, and resolved
 * within, the caller's UIC group (OpenVMS System Services Reference,
 * $SETPRN and $GETJPI). OVMX maps UIC [group,member] onto the task's
 * [gid,uid], the same packing sys$getjpi's JPI$_UIC item returns.
 */

/*
 * SUBSTRATE-AGNOSTIC EXECUTIVE CORE (rd vms-846b, Phase F). This file lives in
 * src/kernel-core/ and names NO <linux/…> symbol: every host primitive it needs
 * goes through the kernel-backend shim. It is the FIRST core facility to bind
 * the host TASK -- process liveness, credentials and accounting -- so it is
 * where the host-task / RCU-lite / sleepable-mutex seam lands (design record
 * docs/design-netbsd-executive-core.md §2, §8 row F). The Linux vms.ko provides
 * the backend (exec_kbackend_linux.h / exec_hash_linux.h); the NetBSD `vms'
 * module will provide its own when proctab joins its SRCS (rd vms-9dc).
 */
#include "vms_internal.h"     /* struct vms_proc, the SS$/args/status codes,
                               * the C-string + fixed-width vocabulary */
#include "exec_kbackend.h"    /* exec_lock/copy/current/task/rcu/mutex */
#include "exec_hash.h"        /* exec_hash_for_each[_safe] / exec_hash_del_rcu */
#include "vms_prot.h"         /* vms_prot_require_priv -- SETIDENT needs CMKRNL */
#include "exec_list.h"        /* exec_list_add_tail -- /NOWAIT completion AST queue */


/*
 * uic_group - the [group] half of a packed UIC.
 *
 * VMS scopes process-name uniqueness and lookup to the UIC group;
 * everything in this file that compares names compares groups first.
 */
static inline uint32_t uic_group(uint32_t uic)
{
    return uic >> 16;
}

/*
 * There is no reaper (rd vms-9f32). A PCB exists exactly as long as its
 * process: the substrate's process-exit hook runs vms_proc_rundown_locked()
 * and frees the row when the process ends (Linux: sched_process_exit, or the
 * do_exit notifier on Alpha; NetBSD: exithook(9)). Nothing scans the table for
 * dead rows, and no row outlives the process it describes.
 */

/*
 * vms_proc_may_read - may `caller` read `target`'s identity?
 *
 * ORACLE-PINNED (vms-2b8 round 3). The full transcript is in
 * docs/oracle/vax73-privileges.md §5; measured on VAX1, OpenVMS
 * VAX V7.3, by driving the caller's own privilege mask with
 * SET PROCESS/PRIVILEGE and reading other processes with F$GETJPI:
 *
 *   NOALL, same UIC group  ($GETJPI AUDIT_SERVER [SYSTEM] USERNAME)
 *                                              -> AUDIT$SERVER
 *   NOALL, other UIC group ($GETJPI TCPIP$FTP_1 [TCPIP$AUX,..])
 *                                              -> %SYSTEM-F-NOPRIV
 *   GROUP only, other UIC group                -> %SYSTEM-F-NOPRIV
 *   WORLD only, other UIC group                -> TCPIP$FTP
 *
 * THE OBVIOUS GUESS IS WRONG AND THE MEASUREMENT IS WHY THIS COMMENT
 * EXISTS. "GROUP to read your own group, WORLD to read anyone" is the
 * rule everybody expects, and this item was dispatched asserting it.
 * The oracle says a same-group read needs NO privilege at all, and that
 * GROUP does not help with a cross-group read -- only WORLD does.
 * Enforcing the guess would have refused reads VMS allows and named the
 * wrong privilege in the refusal message for the rest. CLAUDE.md
 * Rule 10: pin it or do not write it.
 *
 * The privilege consulted is cur_privs (the ENABLED mask), which is what
 * SET PROCESS/PRIVILEGE moved on the oracle -- the authorized mask was
 * untouched throughout and the answers still changed.
 */
bool vms_proc_may_read(const struct vms_proc *caller,
                       const struct vms_proc *target)
{
    if (caller == target)
        return true;
    if (uic_group(caller->uic) == uic_group(target->uic))
        return true;
    return (caller->cur_privs & VMS_PRV_M_WORLD) != 0;
}

/* Forward declaration: find_by_vms_pid() is defined below, but proc_fill_info()
 * needs it to resolve a subprocess's job root for proc_type (vms-c17). Both run
 * under vms_proc_hash_lock and neither sleeps. */
static struct vms_proc *find_by_vms_pid(uint32_t vms_pid);

/*
 * proc_fill_info - snapshot one table row.
 *
 * Called with vms_proc_hash_lock held: the caller copies to userspace
 * after dropping the lock, since copy_to_user() may sleep.
 *
 * `full` is the outcome of vms_proc_may_read(). When it is false the row
 * is REDACTED down to what the oracle's SHOW SYSTEM displays of a
 * process the caller cannot $GETJPI -- its process ID and its process
 * name -- and nothing else. See the vms_procscan_args comment in
 * vms_ioctl.h for why enumeration and identity have different rules on
 * VMS, and why that is a measurement rather than a compromise.
 */
static void proc_fill_info(const struct vms_proc *proc,
                           struct vms_procinfo *info, bool full)
{
    memset(info, 0, sizeof(*info));
    info->vms_pid      = proc->vms_pid;
    /* JPI$_BUFIO / JPI$_DIRIO: the executive's own counts of this process's
     * completed buffered (terminal, mailbox) and direct (ACP disk) requests
     * (rd vms-bd71). Like PAGEFLTS, not withheld from an unprivileged row. */
    info->bufio = proc->io_buffered;
    info->dirio = proc->io_direct;
    info->fields_valid |= VMS_PI_V_BUFIO | VMS_PI_V_DIRIO;
    memcpy(info->prcnam, proc->prcnam, VMS_PRCNAM_SIZE);
    info->prcnam[VMS_PRCNAM_SIZE - 1] = '\0';

    if (!full) {
        /*
         * Say so in the row. A reader must not have to deduce
         * "withheld" from a zero it cannot distinguish from a real
         * value -- see the `redacted` comment in vms_ioctl.h for the
         * fabricated CPU time the first reader printed when it tried.
         */
        info->redacted = 1;
        return;
    }

    /*
     * PROCESS CLASSIFICATION (vms-c17), sourced from the PCB's job_id, which
     * the executive derives from task ancestry at registration
     * (vms_proc_parent_job_id(), src/kernel/vms_module.c) -- never from the
     * process's own word. This is what SHOW USERS reads to fill the
     * Interactive/Subprocess/Batch columns.
     *
     * On Linux job_id is ALWAYS set at registration (vms_module.c): a job root
     * has job_id == vms_pid, a SPAWNed subprocess inherits its root's vms_pid,
     * so the first branch below is the only one taken. On NetBSD the job glue
     * is not yet wired and job_id is 0 (kernel-netbsd/vms_internal.h) -- treat
     * that like a job root and classify by this row's OWN terminal, so a
     * terminal-bound login still reads INTERACTIVE there rather than being
     * forced to OTHER. Either way the value is measured, never fabricated
     * (INV-6); BATCH is never produced (no batch execution engine).
     *
     * Below the redaction early return with the rest of the identity: job
     * membership is not something a row the caller may not $GETJPI hands out
     * (same placement rule as terminal/uic above). find_by_vms_pid() is safe
     * here -- we hold vms_proc_hash_lock and it does not sleep -- and job_id
     * points at the top-of-job root directly, so no chain-walk is needed.
     */
    if (proc->job_id != 0 && proc->job_id != proc->vms_pid) {
        struct vms_proc *root = find_by_vms_pid(proc->job_id);
        info->proc_type = (root && root->network) ? VMS_PROC_T_NETWORK
                        : (root && root->terminal[0])
                            ? VMS_PROC_T_SUBPROCESS : VMS_PROC_T_OTHER;
    } else {
        /* A network object's server process is a NETWORK job (its creator,
         * NETACP, said so with PRC$M_NETWRK; rd dcl-scripting$f-mode). */
        info->proc_type = proc->network ? VMS_PROC_T_NETWORK
                        : proc->terminal[0]
                            ? VMS_PROC_T_INTERACTIVE : VMS_PROC_T_OTHER;
    }

    /* JPI$_PARSE_STYLE_PERM / _IMAGE (rd vms-0b0): the PCB's file-name parse
     * styles, set by $SET_PROCESS_PROPERTIESW; below the redaction return with
     * the rest of what a caller may only read of a process it may $GETJPI. */
    info->parse_style  = (uint8_t)((proc->parse_style_perm  == VMS_PARSE_STYLE_EXTENDED ? VMS_PROCINFO_PS_PERM_EXTENDED  : 0u) |
                                   (proc->parse_style_image == VMS_PARSE_STYLE_EXTENDED ? VMS_PROCINFO_PS_IMAGE_EXTENDED : 0u));
    info->linux_pid    = (uint32_t)proc->linux_pid;
    info->uic          = proc->uic;
    info->current_mode = proc->current_mode;
    info->cur_privs    = proc->cur_privs;
    info->perm_privs   = proc->perm_privs;
    memcpy(info->username, proc->username, VMS_USERNAME_SIZE);
    info->username[VMS_USERNAME_SIZE - 1] = '\0';
    /*
     * The job's terminal is copied out with the rest of the identity --
     * below the early return above, so a row that hit it never reaches
     * this line at all. The oracle refused every $GETJPI item on a
     * cross-group process without WORLD rather than a subset (docs/
     * oracle/vax73-privileges.md §5), so a caller that may not read the
     * row's user name may not read which terminal it is on either.
     * Enforced by tests/qemu/test_kmod_ident.c's scan_d_terminal check
     * (vms-d0b): it fails if this line is ever hoisted above the return.
     */
    memcpy(info->terminal, proc->terminal, VMS_DEVNAM_SIZE);
    info->terminal[VMS_DEVNAM_SIZE - 1] = '\0';

    /*
     * P0 program-region extent (vms-68f.i). Same placement as terminal
     * just above -- below the redaction early return, not above it: a
     * process's memory layout is part of what the oracle's blanket
     * cross-group refusal withholds (docs/oracle/vax73-privileges.md
     * §5), not a fact enumeration alone exposes.
     */
    info->p0_base = proc->p0_base;
    info->p0_limit = proc->p0_limit;

    /*
     * P1 control-region extent (vms-68f.ii). Same placement as p0_base/
     * p0_limit just above -- below the redaction early return, for the
     * same reason: a process's memory layout is part of what the oracle's
     * blanket cross-group refusal withholds.
     */
    info->p1_base = proc->p1_base;
    info->p1_limit = proc->p1_limit;

    /*
     * Authorized JIB quota set (vms-14a). Copied out with the rest of the
     * identity -- below the redaction early return, so a row the caller may not
     * $GETJPI never reaches this line: SHOW PROCESS/QUOTAS is a per-process
     * $GETJPI and the oracle refused every item on a cross-group process
     * without WORLD (docs/oracle/vax73-privileges.md §5), so quota follows
     * username/uic, not vms_pid/prcnam. VMS_PI_V_QUOTA is set ONLY when the
     * process's identity actually carried a sourced quota (quota_valid): an
     * unstamped or quota-less process leaves the bit clear and the reader omits
     * the lines rather than printing a zeroed block as a measured limit
     * (the fabrication class #884 deleted -- INV-6).
     */
    if (proc->quota_valid) {
        info->quota = proc->quota;
        info->fields_valid |= VMS_PI_V_QUOTA;
    }
}

/*
 * Seconds between the VMS system-time base (17-NOV-1858 00:00:00, the
 * Smithsonian Modified Julian Date epoch) and the Unix epoch
 * (01-JAN-1970 00:00:00): 40587 days * 86400. JPI$_LOGINTIM is a VMS
 * quadword of 100-nanosecond units counted from that base. Public
 * arithmetic (the epoch is documented, not reverse-engineered) --
 * CLAUDE.md Rule 8.
 */
#define VMS_EPOCH_OFFSET_SEC   3506716800ULL
#define VMS_TIME_UNITS_PER_SEC 10000000ULL   /* 100ns units */

/*
 * vms_proc_pin_task - the host task backing this PCB, pinned so the caller
 * can read its accounting after dropping vms_proc_hash_lock.
 *
 * Caller MUST hold vms_proc_hash_lock. exec_task_pin() does not sleep, so it
 * is safe under the lock; the heavy, possibly-sleeping accounting read
 * (fill_proc_acct's exec_task_read_acct) is then done by the caller AFTER the
 * lock is dropped, on the pinned handle. Returns NULL if the backing process
 * has already exited (nothing to unpin). The pinned handle is opaque -- the
 * facility never inspects the host task, it only hands the handle back to the
 * shim (exec_task_read_acct / exec_task_unpin).
 */
static exec_task_pin_t *vms_proc_pin_task(const struct vms_proc *proc)
{
    if (!proc->pid_ref)
        return NULL;

    return exec_task_pin(proc->pid_ref);
}

/*
 * fill_proc_acct - source the accounting fields of one row from the real
 * host task the executive owns (vms-a7e).
 *
 * CALLED AFTER vms_proc_hash_lock IS DROPPED, on a handle pinned by
 * vms_proc_pin_task(): exec_task_read_acct() below may sleep (its resident-set
 * read acquires the task's mm) and must not run under the lock.
 *
 * WHERE THE PORTABILITY LINE FALLS (rd vms-846b). The HOST reads -- CPU time,
 * page faults, creation instant, resident pages -- live behind the shim in
 * exec_task_read_acct(), which hands back a substrate-neutral
 * struct exec_proc_acct. This function keeps only the VMS SEMANTICS: the unit
 * conversions (ns -> 10ms, wall-ns -> the 100ns-since-1858 quadword), the
 * JPI$ field mapping and the fields_valid bookkeeping -- the authenticity-
 * critical logic that must never drift between substrates. This is a host-task-
 * PROPERTY read; it is NOT the userspace-arena mapping seam vms_lnm.c waits on.
 *
 * WHY THIS IS NOT A FABRICATION, and where the line is (CLAUDE.md Rule 11,
 * INV-6). CPU time, page faults and resident pages are REAL properties of
 * a real process, measured by the kernel that ran it -- the identical
 * argument the /proc-derived JPI$_CPUTIM already stood on (see jpi_cputim's
 * header in src/libvms/syssvc/sys_process.c). What changes vs. that reader is
 * WHO holds them: the EXECUTIVE now does, sourced from the task its own process
 * table pins by pid_ref, so a VMS command (SHOW SYSTEM) READS an executive
 * facility instead of opening /proc itself as a second source. That is the
 * specific defect docs/oracle/vax73-show-system-process.md §5.1 left standing
 * for Page flts/Pages ("/proc has a figure, but a VMS command is a reader of an
 * executive facility, not a second source").
 *
 * CARRIED ON REDACTED ROWS TOO. This is called for every row the scan
 * returns, redacted or not, because nothing in a SHOW SYSTEM row is
 * privileged on VMS -- the oracle printed the whole accounting row for a
 * cross-group process the caller could not $GETJPI (ibid. §1.2) -- and it
 * sources from the pinned handle, never from info->linux_pid (which
 * redaction zeroes). That is what closes the divergence §1.2 recorded.
 */
static void fill_proc_acct(exec_task_pin_t *pin, struct vms_procinfo *info)
{
    struct exec_proc_acct acct;

    exec_task_read_acct(pin, &acct);

    /*
     * EACH VALID BIT IS SET ONLY WHEN THE BACKEND SOURCED THE FIELD (rd
     * vms-f62). A substrate whose host-task accounting read is not wired
     * leaves the has_* flag 0, so the bit stays CLEAR and SHOW SYSTEM /
     * $GETJPI report the field ABSENT (blank column) -- never the zero the
     * scalar happens to hold. Before this the CPUTIM/PAGEFLTS/LOGINTIM bits
     * were set UNCONDITIONALLY, so the NetBSD/vax backend's zero-stub
     * (exec_kbackend_netbsd.h, host-task read a flagged vms-f62 follow-up) was
     * rendered on the VAX pane as a fabricated "00:00:00.00 / 0 / 0" -- the
     * false-zero lie-of-absence INV-6 forbids. The has_rss gate below always
     * had this discipline; has_cpu/has_faults/has_create bring the other
     * three fields into line.
     */

    /* JPI$_CPUTIM -- CPU time in 10ms units, the quantity JPI$_CPUTIM counts.
     * acct.cpu_ns is the task's user+system time in nanoseconds. For a
     * single-threaded process (the DCL case) this is the whole-process figure;
     * a multithreaded image under-counts its sibling threads' time, an honest
     * approximation stated rather than hidden. */
    if (acct.has_cpu) {
        info->cputim = (uint32_t)(acct.cpu_ns / 10000000ULL);   /* ns -> 10ms */
        info->fields_valid |= VMS_PI_V_CPUTIM;
    }

    /* JPI$_PAGEFLTS -- soft + hard faults taken by this process. */
    if (acct.has_faults) {
        info->pageflts = (uint32_t)acct.page_faults;
        info->fields_valid |= VMS_PI_V_PAGEFLTS;
    }

    /* JPI$_LOGINTIM -- process creation time as a VMS quadword. acct.create_wall_ns
     * is nanoseconds since the Unix epoch (the backend did the host-clock
     * conversion); rebase to the VMS 100ns-since-1858 quadword here. */
    if (acct.has_create) {
        info->logintim = acct.create_wall_ns / 100ULL
                       + VMS_EPOCH_OFFSET_SEC * VMS_TIME_UNITS_PER_SEC;
        info->fields_valid |= VMS_PI_V_LOGINTIM;
    }

    /* JPI$_PPGCNT -- resident set size in pages. A process with no user address
     * space (has_rss == 0, e.g. a kernel thread) reports no page count rather
     * than a zero the reader could not tell from a measured one. */
    if (acct.has_rss) {
        info->pages = (uint32_t)acct.rss_pages;
        info->fields_valid |= VMS_PI_V_PAGES;
    }
}

/*
 * name_is_valid - reject malformed name strings from userspace.
 *
 * This is a trust-boundary check on an untrusted buffer AND the length
 * rule VMS enforces: the executive must never index a string that is
 * not NUL-terminated inside the buffer it was given, and a name that
 * does not fit in VMS_PRCNAM_SIZE is not a legal VMS process name. A
 * zero-length name is also rejected -- an unnamed process is expressed
 * by never calling SETPRN, not by setting the empty name.
 *
 * name is an inbound VMS_PRCNAM_XFER buffer, so an oversized name is
 * VISIBLE here (no NUL within the first VMS_PRCNAM_SIZE bytes) and is
 * rejected rather than truncated -- which is what the oracle does; see
 * the VMS_PRCNAM_XFER comment in vms_ioctl.h for the transcript.
 */
static bool name_is_valid(const char *name)
{
    size_t i;

    for (i = 0; i < VMS_PRCNAM_SIZE; i++) {
        if (name[i] == '\0')
            return i > 0;
    }
    return false;
}

/*
 * find_by_name - locate a live process by name within a UIC group.
 *
 * Caller must hold vms_proc_hash_lock. Name comparison is exact; VMS
 * process names are stored as given (DCL upcases them before they get
 * here, as it does for every other unquoted DCL token).
 */
static struct vms_proc *find_by_name(uint32_t group, const char *name)
{
    struct vms_proc *proc;
    int bkt;

    exec_hash_for_each(vms_proc_hash, bkt, proc, hash_node) {
        if (uic_group(proc->uic) != group)
            continue;
        if (proc->prcnam[0] == '\0')
            continue;
        if (strncmp(proc->prcnam, name, VMS_PRCNAM_SIZE) == 0)
            return proc;
    }
    return NULL;
}

/*
 * find_by_vms_pid - locate a process by its VMS process ID.
 *
 * Caller must hold vms_proc_hash_lock.
 */
static struct vms_proc *find_by_vms_pid(uint32_t vms_pid)
{
    struct vms_proc *proc;
    int bkt;

    exec_hash_for_each(vms_proc_hash, bkt, proc, hash_node) {
        if (proc->vms_pid == vms_pid)
            return proc;
    }
    return NULL;
}

/*
 * find_task_row - the row of process `vms_pid` that is the task `tgid` (rd
 * vms-e70f). An image task (CONTINUE, DCL's RUN) shares its creator's VMS PID,
 * so a VMS PID can name two rows; the one that created a subprocess, or armed
 * its completion, is the one its termination record and completion belong to
 * -- the row that will $WAITFR and GETEXIT. Falls back to the PID alone.
 */
static struct vms_proc *find_task_row(uint32_t vms_pid, uint32_t tgid)
{
    struct vms_proc *proc;
    int bkt;

    if (tgid) {
        exec_hash_for_each(vms_proc_hash, bkt, proc, hash_node) {
            if (proc->vms_pid == vms_pid && (uint32_t)proc->linux_pid == tgid)
                return proc;
        }
    }
    return find_by_vms_pid(vms_pid);
}

/*
 * vms_proc_access_identity - the UIC and ENABLED privileges the executive holds
 * for the process `vms_pid`, for an access decision made on its behalf (rd
 * vms-046: NETACP asking whether a requester could use the reply mailbox it
 * named). Read under vms_proc_hash_lock and returned by value, so the caller
 * decides with no table lock held. Asking about another process is reading its
 * identity, so the $GETJPI rule applies (vms_proc_may_read). SS__NORMAL,
 * SS__NONEXPR (no such process) or SS__NOPRIV.
 */
uint32_t vms_proc_access_identity(const struct vms_proc *caller, uint32_t vms_pid,
                                  uint32_t *uic, uint64_t *privs)
{
    struct vms_proc *target;
    uint32_t st;

    exec_lock(&vms_proc_hash_lock);
    target = find_by_vms_pid(vms_pid);
    if (!target) {
        st = SS__NONEXPR;
    } else if (!vms_proc_may_read(caller, target)) {
        st = SS__NOPRIV;
    } else {
        *uic   = target->uic;
        *privs = target->cur_privs;
        st = SS__NORMAL;
    }
    exec_unlock(&vms_proc_hash_lock);
    return st;
}

/*
 * vms_lnm_proc_gone - LNM$PROCESS housekeeping for a PCB being torn down
 * (rd vms-ef21). Called by each substrate's vms_proc_free_claimed() AFTER the
 * row is unhashed and WITHOUT vms_proc_hash_lock held. If another row still
 * carries the same VMS PID, the departing task was an image DCL activated
 * through the fork()+execve() path (REGISTER_CONTINUE): that is image rundown,
 * so only the user-mode process names go. If none does, the VMS process itself
 * is gone and its whole process table goes with it.
 */
void vms_lnm_proc_gone(struct vms_proc *proc)
{
    bool shared;

    if (!proc || proc->vms_pid == 0)
        return;
    exec_lock(&vms_proc_hash_lock);
    shared = find_by_vms_pid(proc->vms_pid) != NULL;
    exec_unlock(&vms_proc_hash_lock);
    vms_lnm_rundown(proc->vms_pid, shared ? PSL_C_USER : PSL_C_KERNEL);
}

/*
 * find_by_linux_pid - locate a process by the Linux pid (thread-group id)
 * backing its PCB. Unlike find_by_vms_pid(), this is unambiguous even when
 * several rows SHARE one VMS PID: an image DCL activated through the
 * fork()+execve() fallback runs as a continuation of DCL's identity
 * (VMS_IOCTL_REGISTER_CONTINUE) and so carries DCL's VMS PID, but its own
 * distinct Linux pid. This is the lookup behind VMS_JPI_SEL_LINUX_PID, the
 * primitive RUN uses to read that child's true completion $STATUS (vms-707).
 *
 * Caller must hold vms_proc_hash_lock.
 */
static struct vms_proc *find_by_linux_pid(uint32_t linux_pid)
{
    struct vms_proc *proc;
    int bkt;

    exec_hash_for_each(vms_proc_hash, bkt, proc, hash_node) {
        if ((uint32_t)proc->linux_pid == linux_pid)
            return proc;
    }
    return NULL;
}

/*
 * vms_ioctl_hiber - $HIBER, executive-resident and AST-interruptible (vms-feb).
 *
 * Blocks the caller in the executive until a $WAKE is pending for it OR an AST
 * becomes deliverable to it (vms_ast_has_deliverable, the same containment
 * bound vms_ioctl_deliverast uses). Returns `woken` = 1 when a $WAKE released
 * it (consuming the sticky wake bit) and 0 when an AST did. sys$hiber drains and
 * runs the deliverable ASTs in userspace after each return and re-enters here
 * until woken == 1 -- so an AST that does not itself $WAKE resumes the wait,
 * exactly as VMS re-hibernates after an AST that does not $WAKE (VSI System
 * Services Reference, $HIBER: "the process continues to hibernate until a wake
 * request is issued").
 *
 * The predicate is re-tested under hiber_lock on every wake and has PRIORITY
 * over a signal (matching vms_ioctl_waitfr): a bare signal does NOT end $HIBER
 * -- only a $WAKE or a deliverable AST does -- so an interrupted wait with
 * neither condition true returns -ERESTARTSYS and libvmssys re-enters.
 *
 * LOCK ORDER: hiber_lock OUTER, ast_state->lock INNER (via
 * vms_ast_has_deliverable). The enqueue+notify paths drop ast_state->lock
 * BEFORE taking hiber_lock (vms_ast_notify_arrival), so the two are never held
 * in the opposite order. exec_cv_wait is entered holding only hiber_lock.
 */
long vms_ioctl_hiber(struct vms_proc *proc, unsigned long arg)
{
    struct vms_hiber_args args;
    uint8_t cur_mode;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    exec_lock(&proc->mode_lock);
    cur_mode = proc->current_mode;
    exec_unlock(&proc->mode_lock);

    exec_lock(&proc->hiber_lock);
    for (;;) {
        if (proc->wake_pending) {
            proc->wake_pending = 0;
            args.woken = 1;
            break;
        }
        if (vms_ast_has_deliverable(proc, cur_mode)) {
            args.woken = 0;
            break;
        }
        if (exec_cv_wait(&proc->hiber_wq, &proc->hiber_lock)) {
            /* Interrupted with neither condition true. Re-test both (priority
             * over the signal), else hand back -ERESTARTSYS. */
            if (proc->wake_pending) {
                proc->wake_pending = 0;
                args.woken = 1;
                break;
            }
            if (vms_ast_has_deliverable(proc, cur_mode)) {
                args.woken = 0;
                break;
            }
            exec_unlock(&proc->hiber_lock);
            return -ERESTARTSYS;
        }
    }
    exec_unlock(&proc->hiber_lock);

    args.status = SS__NORMAL;
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_wake - $WAKE, executive-resident (vms-feb).
 *
 * Sets the sticky wake bit on the target and wakes it if it is hibernating.
 * The target is the caller itself when vms_pid == 0 (or names the caller's own
 * VMS PID) -- the self-directed $WAKE a write-attention AST issues to end its
 * own process's $HIBER, which is what MMK's send_cmd_and_wait needs -- and no
 * privilege is required for that. Waking ANOTHER process is gated by
 * vms_proc_may_read (GROUP for the same UIC group, else WORLD), the same
 * cross-process control gate $DELPRC/$GETJPI use; OVMX pins $WAKE to that gate
 * as a design choice (CLAUDE.md Rule 8 -- VMS gates $WAKE on GROUP/WORLD; the
 * exact predicate is OVMX's, stated not implied).
 *
 * wake_pending is sticky: a $WAKE with no $HIBER outstanding is remembered and
 * consumed by the next $HIBER (VSI System Services Reference, $WAKE).
 */
long vms_ioctl_wake(struct vms_proc *proc, unsigned long arg)
{
    struct vms_wake_args args;
    struct vms_proc *target;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    if (args.vms_pid == 0 || args.vms_pid == proc->vms_pid) {
        /* Self-wake: no lookup, no privilege check. */
        exec_lock(&proc->hiber_lock);
        proc->wake_pending = 1;
        exec_cv_broadcast(&proc->hiber_wq);
        exec_unlock(&proc->hiber_lock);
        args.status = SS__NORMAL;
        goto out;
    }

    /* Cross-process: hold hash_lock across taking the target's hiber_lock so
     * the target cannot be reaped between the lookup and the wake. hiber_lock
     * nests INSIDE hash_lock -- a fresh edge (nothing takes hash_lock while
     * holding a hiber_lock). */
    exec_lock(&vms_proc_hash_lock);
    target = find_by_vms_pid(args.vms_pid);
    if (!target) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NONEXPR;
        goto out;
    }
    if (!vms_proc_may_read(proc, target)) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NOPRIV;
        goto out;
    }
    exec_lock(&target->hiber_lock);
    target->wake_pending = 1;
    exec_cv_broadcast(&target->hiber_wq);
    exec_unlock(&target->hiber_lock);
    exec_unlock(&vms_proc_hash_lock);
    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_setprn - set the calling process's name ($SETPRN).
 *
 * VMS returns SS$_DUPLNAM when the name is already in use within the
 * UIC group; the name is otherwise recorded in the executive, where
 * every other process can see it.
 */
long vms_ioctl_setprn(struct vms_proc *proc, unsigned long arg)
{
    struct vms_setprn_args args;
    struct vms_proc *clash;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    if (!name_is_valid(args.prcnam)) {
        args.status = SS__IVLOGNAM;
        goto out;
    }

    /* A name freed by an exited process must be available again. */

    exec_lock(&vms_proc_hash_lock);
    clash = find_by_name(uic_group(proc->uic), args.prcnam);
    if (clash && clash != proc) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__DUPLNAM;
        goto out;
    }
    memcpy(proc->prcnam, args.prcnam, VMS_PRCNAM_SIZE);
    proc->prcnam[VMS_PRCNAM_SIZE - 1] = '\0';
    exec_unlock(&vms_proc_hash_lock);

    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_getjpi - resolve a process and return its table row.
 *
 * Selects the caller, a process by VMS PID, or -- the case that makes
 * a process name mean anything -- a process by name within the
 * caller's UIC group. VMS returns SS$_NONEXPR when no such process
 * exists.
 *
 * READING ANOTHER PROCESS IS AUTHORIZED, NOT FREE (vms-2b8 round 3).
 * Until this change the PID selector returned any row in the table to
 * any caller, so an unprivileged process could read the user name, UIC
 * and privilege mask of every process on the system -- and it was newly
 * reachable, because the same round opened /dev/vms to unprivileged
 * callers. vms_proc_may_read() decides, and its rule is oracle-measured
 * (see the comment on that function). A refused read returns
 * SS$_NOPRIV (36) and NO row at all, which is what the oracle does: on
 * VAX 7.3 a privilege-less caller was refused every single JPI item on
 * a cross-group process, so the refusal is on the process rather than
 * on the item, and there is no partial answer to hand back.
 *
 * The NAME selector needs no separate check: find_by_name() searches
 * only the caller's own UIC group, and a same-group read requires no
 * privilege on the oracle. Whether WORLD should WIDEN that search to
 * the whole system is NOT pinned -- OVMX therefore does not do it
 * rather than guess (Rule 10).
 */
long vms_ioctl_getjpi(struct vms_proc *proc, unsigned long arg)
{
    struct vms_getjpi_args args;
    struct vms_proc *target;
    exec_task_pin_t *acct_task;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    if (args.select == VMS_JPI_SEL_PRCNAM && !name_is_valid(args.sel_prcnam)) {
        memset(&args.info, 0, sizeof(args.info));
        args.status = SS__IVLOGNAM;
        goto out;
    }


    exec_lock(&vms_proc_hash_lock);
    switch (args.select) {
    case VMS_JPI_SEL_SELF:
        target = proc;
        break;
    case VMS_JPI_SEL_PID:
        target = find_by_vms_pid(args.info.vms_pid);
        break;
    case VMS_JPI_SEL_PRCNAM:
        target = find_by_name(uic_group(proc->uic), args.sel_prcnam);
        break;
    default:
        target = NULL;
        exec_unlock(&vms_proc_hash_lock);
        memset(&args.info, 0, sizeof(args.info));
        args.status = SS__BADPARAM;
        goto out;
    }

    if (!target) {
        exec_unlock(&vms_proc_hash_lock);
        memset(&args.info, 0, sizeof(args.info));
        args.status = SS__NONEXPR;
        goto out;
    }

    if (!vms_proc_may_read(proc, target)) {
        exec_unlock(&vms_proc_hash_lock);
        memset(&args.info, 0, sizeof(args.info));
        args.status = SS__NOPRIV;
        goto out;
    }

    proc_fill_info(target, &args.info, true);
    acct_task = vms_proc_pin_task(target);
    exec_unlock(&vms_proc_hash_lock);

    /* Accounting is sourced from the pinned task AFTER the lock is dropped
     * (fill_proc_acct may sleep). See its header. */
    if (acct_task) {
        fill_proc_acct(acct_task, &args.info);
        exec_task_unpin(acct_task);
    }

    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * username_is_valid - trust-boundary check on an inbound name buffer.
 *
 * The executive must never index a string that is not NUL-terminated
 * inside the buffer userspace handed it. A zero-length user name is
 * also rejected: "no identity" is expressed by never calling SETIDENT,
 * not by stamping the empty name -- otherwise a process could erase its
 * user name and every reader would have to guess whether "" meant
 * "never authenticated" or "authenticated as nobody".
 *
 * Nothing else is checked. OVMX does not invent a character-set or
 * length rule for user names (CLAUDE.md Rule 10): SYSUAF is the
 * authority on which names exist, and a name that is not in SYSUAF
 * never reaches here because the caller could not authenticate it.
 */
static bool username_is_valid(const char *name)
{
    size_t i;

    for (i = 0; i < VMS_USERNAME_SIZE; i++) {
        if (name[i] == '\0')
            return i > 0;
    }
    return false;
}

/*
 * vms_ioctl_setident - stamp an authenticated identity on the caller.
 *
 * THE RULE THIS ENFORCES, and the reason the item exists: a process
 * cannot grant itself a privilege it was not given.
 *
 * A caller holding SETPRV may establish any identity -- that is what
 * SETPRV means on VMS, and it is what LOGINOUT holds while it turns
 * itself into the user's process. A caller WITHOUT SETPRV may only
 * establish an identity that is weaker than or equal to its own: the
 * new authorized mask must be a subset of its current authorized mask,
 * and neither its UIC nor its user name may change.
 *
 * THE EXACT SCOPE OF THAT GUARANTEE, corrected in round 6 because the
 * earlier wording here ("no sequence of calls walks a process back up")
 * was FALSE and was disproved by execution. It is one-way FOR THIS
 * THREAD GROUP. It says nothing about a NEW task: vms_proc_register()
 * in vms_module.c derives a fresh authorized mask from
 * capable(CAP_SYS_ADMIN) and a fresh UIC from the task's real
 * credentials, and inherits nothing from the parent's row. So a process
 * that drops to FIELD/[200,10] and then forks a child which is STILL
 * LINUX ROOT gives that child CMKRNL|CMEXEC|SYSNAM|GRPNAM|SETPRV|WORLD at
 * registration, and SETPRV is precisely what lets it stamp itself
 * SYSTEM. The reduction survived exactly until the next fork.
 *
 * What closes that is not a rule in here -- it is tools/vms_login.c
 * dropping the session's Linux credentials to the authenticated user's
 * UIC before exec, so the child's derivation produces the unprivileged
 * answer instead of the privileged one. The two halves are load-bearing
 * together: this function refuses a claim, and the credential drop is
 * what makes the claimant unprivileged in the first place.
 *
 * STILL OUTSIDE THE MODEL, and stated rather than implied: a process
 * that legitimately holds CAP_SYS_ADMIN (PID 1, and any not-yet-dropped
 * pre-authentication session -- LOGINOUT, VMSSSHD -- before it drops)
 * registers with the enforced mask no matter what its parent held. That
 * is not a hole this check can close -- a task with CAP_SYS_ADMIN can
 * rmmod the executive -- but it does mean the SET of root-privileged VMS
 * processes at any moment is itself a security property: every entry
 * point that establishes identity before dropping Linux credentials
 * belongs in it, and NOT WRITING A COUNT here is deliberate -- a number
 * in a comment is a claim nothing forces to stay true when a new
 * pre-authentication entry point (this round adds VMSSSHD) is added
 * beside it. Grep for CAP_SYS_ADMIN-holding callers of
 * vms_kif_setident() to get the current membership, not this comment.
 *
 * SEMANTICS PIN (docs/oracle/vax73-privileges.md §3): SETPRV is what
 * authorizes EXCEEDING the authorized mask, not what authorizes USING
 * it. Measured on the oracle -- with SETPRV removed from the current
 * mask, SET PROCESS/PRIVILEGE=SYSPRV still returned %X10000001 because
 * SYSPRV was in the authorized mask. The subset test below is the same
 * rule applied to establishing an identity rather than enabling a
 * privilege.
 *
 * SS$_NOPRIV (36, %SYSTEM-F-NOPRIV, "insufficient privilege or object
 * protection violation") is oracle-pinned in the same session.
 */
long vms_ioctl_setident(struct vms_proc *proc, unsigned long arg)
{
    struct vms_ident_args args;
    bool has_setprv;
    uint64_t authorized;
    uint32_t cur_uic;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    if (!username_is_valid(args.username)) {
        args.status = SS__IVLOGNAM;
        goto out;
    }

    /*
     * Read the caller's CURRENT authorization before deciding, and hold
     * the decision and the write under the same locks -- otherwise two
     * concurrent SETIDENTs on the same process could each check against
     * the mask the other is about to replace and both succeed.
     *
     * hash_lock OUTER, mode_lock INNER (see struct vms_proc). The pair
     * is held together only here, so there is no ordering to violate.
     */
    exec_lock(&vms_proc_hash_lock);
    exec_lock(&proc->mode_lock);

    /*
     * CMKRNL, FIRST. Stamping a process's user name,
     * UIC and privilege masks is what LOGINOUT does on VMS by writing the PCB
     * and JIB in KERNEL MODE -- LOGINOUT is installed with CMKRNL for exactly
     * that, and no system service lets a program change its own identity.
     * So the executive requires CMKRNL among the caller's ENABLED privileges
     * before any of the rules below: a process without it is refused
     * SS$_NOPRIV even to re-stamp its own identity, and even if it holds
     * SETPRV (which on VMS would first have to enable CMKRNL to do this).
     * NEGCTL-ANCHORED (setident-cmkrnl-unchecked).
     */
    if (vms_prot_require_priv(proc->cur_privs, VMS_PRV_M_CMKRNL) != SS__NORMAL) {
        exec_unlock(&proc->mode_lock);
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NOPRIV;
        goto out;
    }

    /*
     * ONLY DURING LOGIN (rd vms-a2c). On VMS a process's identity is set by
     * LOGINOUT while it logs the process in, and by nothing afterwards. So
     * SETIDENT is honoured only in a LOGIN process -- one its creator made
     * for LOGINOUT (CREPRC_PCB with VMS_CREPRC_PCB_F_LOGIN) -- and only until
     * the image after LOGINOUT is activated. A process that is not logging
     * in is refused, CMKRNL or not.
     * NEGCTL-ANCHORED (setident-outside-login).
     */
    if (proc->login_images == 0) {
        exec_unlock(&proc->mode_lock);
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NOPRIV;
        goto out;
    }

    has_setprv = (proc->cur_privs & VMS_PRV_M_SETPRV) != 0;
    authorized = proc->perm_privs;
    cur_uic    = proc->uic;

    if (!has_setprv) {
        /*
         * Subset test on the WHOLE mask, including bits the executive
         * does not enforce. A stored-but-unenforced privilege is still
         * reported to the user by SHOW PROCESS/PRIVILEGES, so letting a
         * process add one would let it lie about itself to every reader
         * -- which is the same defect in a quieter costume.
         */
        if ((args.authorized_privs & ~authorized) != 0 ||
            args.uic != cur_uic) {
            exec_unlock(&proc->mode_lock);
            exec_unlock(&vms_proc_hash_lock);
            args.status = SS__NOPRIV;
            goto out;
        }
        /*
         * THE USER NAME IS UNDER THE SAME GUARD AS THE UIC (vms-2b8
         * round 3). Without it this ioctl guarded the two fields nobody
         * displays and left the one every reader shows completely
         * unprotected: a process that had genuinely setuid()'d away from
         * root could pass its OWN uic and its OWN mask -- satisfying
         * both clauses above by construction -- with the name "SYSTEM",
         * and be reported as SYSTEM by $GETJPI to every process from
         * then on. A user name is not something a process may choose
         * (CLAUDE.md Rule 10); it comes from SYSUAF through something
         * holding SETPRV, or it does not come.
         *
         * strncmp rather than memcmp: both buffers are NUL-terminated
         * inside VMS_USERNAME_SIZE (proc->username by construction,
         * args.username by username_is_valid above), and bytes past the
         * NUL are not part of the name -- comparing them would refuse a
         * caller re-stamping its own name from a differently-padded
         * buffer.
         */
        if (strncmp(proc->username, args.username, VMS_USERNAME_SIZE) != 0) {
            exec_unlock(&proc->mode_lock);
            exec_unlock(&vms_proc_hash_lock);
            args.status = SS__NOPRIV;
            goto out;
        }
    }

    /*
     * Store the name normalized: copy up to the NUL and leave the rest
     * zero, so the field the comparison above reads is never a mixture
     * of a name and whatever padding a caller happened to send.
     */
    memset(proc->username, 0, VMS_USERNAME_SIZE);
    strncpy(proc->username, args.username, VMS_USERNAME_SIZE - 1);
    proc->uic        = args.uic;
    proc->perm_privs = args.authorized_privs;
    /*
     * OVMX DESIGN CHOICE, labelled in vms_ioctl.h: current privileges
     * are set equal to authorized. OpenVMS distinguishes AUTHORIZE's
     * /PRIVILEGES from /DEFPRIVILEGES; the OVMX SYSUAF record carries a
     * single uaf$q_priv quadword, so OVMX has one mask.
     */
    proc->cur_privs  = args.authorized_privs;

    /*
     * Authorized JIB quota set (vms-14a). Stamped with the rest of the identity
     * under both locks, so a reader never sees this process's new quota beside
     * its old name. quota_valid gates it: a caller with no SYSUAF quota to
     * establish (quota_valid == 0) leaves the process's quota block unsourced,
     * and proc_fill_info omits VMS_PI_V_QUOTA rather than reporting a zeroed
     * block as measured (INV-6).
     */
    proc->quota_valid = args.quota_valid ? 1 : 0;
    if (proc->quota_valid)
        proc->quota = args.quota;

    exec_unlock(&proc->mode_lock);
    exec_unlock(&vms_proc_hash_lock);

    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_proc_apply_ticket_identity - stamp a creator-given DETACHED identity onto
 * a row the executive has just made for it (NetBSD's vms_proc_create_for; the
 * identity was authorized against the creator's row by vms_ioctl_creprc_pcb). Same field set and lock order as vms_ioctl_setident; no quota block
 * is sourced (honest omission, as for any $CREPRC child).
 */
void vms_proc_apply_ticket_identity(struct vms_proc *proc, const char *username,
                                    uint32_t uic, uint64_t privs)
{
    exec_lock(&vms_proc_hash_lock);
    exec_lock(&proc->mode_lock);
    memset(proc->username, 0, VMS_USERNAME_SIZE);
    strncpy(proc->username, username, VMS_USERNAME_SIZE - 1);
    proc->uic        = uic;
    proc->perm_privs = privs;
    proc->cur_privs  = privs;
    exec_unlock(&proc->mode_lock);
    exec_unlock(&vms_proc_hash_lock);
}

/*
 * vms_ioctl_establish_system - construct the SYSTEM identity onto the
 * caller (vms-a17e).
 *
 * See struct vms_establish_system_args in vms_ioctl.h for the full design
 * rationale (the OPA0: precedent applied to identity) and
 * VMS_SYSTEM_UIC/VMS_PRV_M_SYSTEM_ALL in vms_internal.h for where the
 * constants are grounded. In one line: this is vms_ioctl_setident() with
 * the identity fixed to a constant the executive owns instead of a value
 * the caller read out of SYSUAF, so PROVISION.EXE (the only caller) never
 * has to open SYS$SYSTEM:SYSUAF.DAT to become SYSTEM.
 *
 * AUTHORIZATION IS THE CALLER SHAPE (rd vms-5df4, design sec 4 A2):
 * the dispatcher resolves the caller's PCB (vms_proc_find_or_err) --
 * every session has one from its creator, so a stamped proc != NULL
 * here is refused SS$_NOPRIV, the same status vms_ioctl_setident()
 * returns for the analogous refusal. Only the creatorless boot task
 * (proc == NULL) may establish, and only once (the flag below). No
 * substrate credential (capable/kauth) guards this path anymore.
 *
 * ONCE PER BOOT (rd vms-a2c, design note 3.1's bootstrap exception). VMS
 * system initialization creates the one system process; it does not hand
 * the system identity to whoever asks later. So does this: the boot task
 * (PID 1, ovmx_init) calls it once, before it creates anything, and every
 * later process gets its identity from its creator ($CREPRC, CREPRC_PCB).
 * A second call -- by anyone, the boot task included -- is refused
 * SS$_NOPRIV and changes nothing. The flag lives with the process table and
 * is set under the same hash_lock as the stamp, so two racing first calls
 * cannot both win.
 *
 * Locking mirrors vms_ioctl_setident(): hash_lock outer, mode_lock inner,
 * both held across the whole read-decide-write so no concurrent caller on
 * this same process can interleave with the write.
 */
static bool vms_system_established;

long vms_ioctl_establish_system(struct vms_proc *proc, unsigned long arg)
{
    struct vms_establish_system_args args;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    /* DOCTRINE (design sec 4 A2 + the once-per-boot note above; rd vms-5df4):
     * a session ALWAYS has a PCB from its creator (#1681 -- registration by
     * ioctl is gone), and vms_proc_find_or_err() hands that PCB in; only the
     * creatorless boot task arrives with proc == NULL. The caller-shape IS
     * the authorization: no substrate credential on this path (the old
     * capable()/kauth ISSUSER gate is gone -- Baron, epic vms-8e6: root-user
     * constructs are never used for authorization), the once-only flag below
     * is the second invariant, and a session can no more construct SYSTEM
     * for itself than a peer can send it an identity. */
    if (proc != NULL) {
        args.status = SS__NOPRIV;
        goto out;
    }

    exec_lock(&vms_proc_hash_lock);
    /* NEGCTL-ANCHORED (establish-system-not-once) */
    if (vms_system_established) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NOPRIV;
        goto out;
    }
    vms_system_established = true;
    exec_unlock(&vms_proc_hash_lock);

    /*
     * THE BOOT TASK'S PCB (rd vms-2a5, design note 3.1). Every other process
     * gets its PCB from its creator (VMS_IOCTL_CREPRC_PCB); the boot task has
     * no creator, so this one call makes its PCB, as VMS system initialization
     * creates the system process. The flag above is already set, so no second
     * task can reach here.
     */
    if (!proc) {
        proc = vms_proc_create_boot_task();
        if (!proc) {
            args.status = SS__INSFMEM;
            goto out;
        }
    }

    exec_lock(&vms_proc_hash_lock);
    exec_lock(&proc->mode_lock);

    memset(proc->username, 0, VMS_USERNAME_SIZE);
    strncpy(proc->username, "SYSTEM", VMS_USERNAME_SIZE - 1);
    proc->uic        = VMS_SYSTEM_UIC;
    proc->perm_privs = VMS_PRV_M_SYSTEM_ALL;
    proc->cur_privs  = VMS_PRV_M_SYSTEM_ALL;

    exec_unlock(&proc->mode_lock);
    exec_unlock(&vms_proc_hash_lock);

    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_procscan - enumerate the process table (SHOW SYSTEM's reader).
 *
 * Returns the row at the incoming cursor and advances it. The scan ends
 * with SS$_NONEXPR, matching what $PROCESS_SCAN returns once a wildcard
 * search is exhausted.
 *
 * The cursor is an ordinal over the hash walk, so a row can be missed or
 * repeated if the table changes mid-scan. VMS has the same property --
 * SHOW SYSTEM is a sample of a live system, not a transaction.
 *
 * ROWS THE CALLER MAY NOT READ ARE REDACTED, NOT OMITTED (vms-2b8
 * round 3). Before this change the scan handed every field of every row
 * to every caller, which -- once /dev/vms was opened to unprivileged
 * processes in the same round -- let any process enumerate the user
 * name, UIC and privilege mask of the entire system. It was proven by
 * execution against a real /dev/vms, not argued.
 *
 * The fix is shaped by two measurements taken on the oracle in the same
 * privilege-less state (docs/oracle/vax73-privileges.md §5):
 * SHOW SYSTEM listed EVERY process including a cross-group one, with
 * its name; $GETJPI on that same process was refused every item. So
 * enumeration is not privileged on VMS and identity is, and a row the
 * caller cannot $GETJPI comes back carrying only what SHOW SYSTEM shows
 * of it. Skipping it instead would hide a process VMS displays.
 */
long vms_ioctl_procscan(struct vms_proc *proc, unsigned long arg)
{
    struct vms_procscan_args args;
    struct vms_proc *cur, *target = NULL;
    exec_task_pin_t *acct_task;
    uint32_t ordinal = 0;
    int bkt;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;


    exec_lock(&vms_proc_hash_lock);
    exec_hash_for_each(vms_proc_hash, bkt, cur, hash_node) {
        if (ordinal == args.index) {
            target = cur;
            break;
        }
        ordinal++;
    }

    if (!target) {
        exec_unlock(&vms_proc_hash_lock);
        memset(&args.info, 0, sizeof(args.info));
        args.status = SS__NONEXPR;
        goto out;
    }

    proc_fill_info(target, &args.info, vms_proc_may_read(proc, target));
    acct_task = vms_proc_pin_task(target);
    exec_unlock(&vms_proc_hash_lock);

    /* Accounting is carried on EVERY row -- redacted or not -- and sourced
     * from the pinned task after the lock is dropped (fill_proc_acct may
     * sleep). A SHOW SYSTEM row is not privileged on VMS; see fill_proc_acct
     * and docs/oracle/vax73-show-system-process.md §1.2. */
    if (acct_task) {
        fill_proc_acct(acct_task, &args.info);
        exec_task_unpin(acct_task);
    }

    args.index++;
    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/* ================================================================
 * $EXIT / $STATUS and CLI invocation context (vms-f60d)
 *
 * The executive half of IMGACT's VMS-standard image return path
 * (src/imgact/imgact.c, src/imgact/include/ovmx_activation.h). When a
 * VMS-standard image's port crt0 (__main -> decc$main -> main) returns a
 * condition value, IMGACT records it here as the process's completion
 * $STATUS instead of fabricating an exit code in userspace; and the CLI
 * context IMGACT presents to that crt0 (cliflag + the invoking command
 * line) is READ from the executive rather than a Linux env-var shim.
 * ================================================================ */

/* Decode a VMS condition value into the $STATUS/$SEVERITY fields the DCL
 * Dictionary defines: bit<0> (STS$M_SUCCESS) is the success bit and
 * bits<2:0> (STS$V_SEVERITY) the severity. Repeated here rather than
 * pulled from stsdef.h, which is not on the executive include path. */
#define VMS_STS_M_SUCCESS  0x1u
#define VMS_STS_M_SEVERITY 0x7u

/*
 * spawn_notify_deliver - deliver a /NOWAIT spawn completion to `parent`
 * (vms-e9a B1, docs/design-libspawn-ovmx.md §3b): queue the parent's completion
 * AST (if one was armed) and set the parent's completion event flag (if one was
 * armed). This is the executive-resident half of LIB$SPAWN's efn/astadr
 * contract -- the parent asked to be told when its subprocess exits, and this
 * is the moment the executive tells it, across the process boundary no
 * per-process fake could cross (Rule 9 / INV-6).
 *
 * CALLER MUST HOLD vms_proc_hash_lock. That is what keeps `parent` alive across
 * the delivery -- the same reason vms_ioctl_wake takes hash_lock across waking
 * its target: a concurrent reap must not free the PCB in the gap. The AST entry
 * is therefore allocated with the ATOMIC allocator (hash_lock is a spinlock on
 * Linux), exactly as the mailbox write-attention path (vms_mbx.c) allocates
 * under mbx->lock.
 *
 * LOCK ORDER under the held hash_lock: parent->ast[mode].lock (innermost, then
 * dropped) BEFORE vms_ast_notify_arrival takes parent->hiber_lock -- the same
 * ast_state->lock -> hiber_lock ordering every enqueue path observes; and
 * hiber_lock nested under hash_lock is the established edge vms_ioctl_wake uses.
 * The completion EF set (vms_ef_set_for -> parent->ef.lock) is an independent
 * leaf under hash_lock, taken after the AST work is done.
 */
static void spawn_notify_deliver(struct vms_proc *parent, uint32_t efn,
                                 uint64_t astadr, uint64_t astprm, uint8_t acmode)
{
    if (astadr != 0 && acmode <= PSL_C_USER) {
        struct vms_ast_entry *ast = exec_zalloc_atomic(sizeof(*ast));
        if (ast) {
            struct vms_ast_state *ast_state = &parent->ast[acmode];

            ast->astadr = astadr;
            ast->astprm = astprm;
            ast->acmode = acmode;

            exec_lock(&ast_state->lock);
            if (ast_state->count < VMS_AST_MAX_PER_MODE) {
                exec_list_add_tail(&ast->list, &ast_state->pending);
                ast_state->count++;
                exec_unlock(&ast_state->lock);
                /* Wake the parent if it is hibernating so its $HIBER drains and
                 * RUNS the completion AST (vms-feb), rather than waiting for an
                 * explicit $SETAST(1). Done after ast_state->lock is dropped. */
                vms_ast_notify_arrival(parent);
            } else {
                /* Parent's AST quota for this mode is full: drop the AST, as the
                 * mailbox write-attention path treats a full queue. */
                exec_free(ast);
                exec_unlock(&ast_state->lock);
            }
        }
    }

    if (efn != VMS_EF_NONE)
        (void)vms_ef_set_for(parent, efn);
}

/*
 * vms_proc_deliver_abnormal_completion - deliver a /NOWAIT spawn completion for
 * a subprocess being reclaimed WITHOUT having recorded an exit (vms-2a4, the
 * vms-e9a B1 edge). vms_ioctl_setexit delivers an armed completion only on the
 * $EXIT/SETEXIT path; a subprocess KILLED before that -- SIGKILL, a crash, a
 * segfault -- would otherwise be freed with compl_armed still set and its
 * parent's $WAITFR / completion AST would hang forever. Real VMS notifies the
 * creator on abnormal subprocess deletion too (termination mailbox / $DELPRC),
 * so this synthesizes an abnormal $STATUS (SS$_ABORT) as the child's completion
 * condition -- it never recorded one of its own -- and fires the same EF-set +
 * AST-queue delivery vms_ioctl_setexit uses.
 *
 * CALLER MUST HOLD vms_proc_hash_lock and must have ALREADY UNLINKED `child`
 * from vms_proc_hash (the ownership claim). Called from
 * vms_proc_rundown_locked(), the one deletion path: the substrate's
 * process-exit hook, which unlinks under this lock (rd vms-9f32). Holding hash_lock keeps the parent
 * PCB alive across the lookup + delivery, exactly as vms_ioctl_setexit's in-band
 * delivery relies on. One-shot: compl_armed is cleared as it fires, so whichever
 * claim point reaches the entry first delivers and the other is a no-op -- the
 * already-exited / exited-then-reaped races never double-deliver. A parent that
 * has itself exited (find returns NULL) simply has nothing to notify -- no
 * fabrication, no hang.
 *
 * Recording the synthesized status on `child` before delivery keeps the PCB
 * self-consistent for the brief window before it is freed.
 */
void vms_proc_deliver_abnormal_completion(struct vms_proc *child)
{
    struct vms_proc *parent;
    uint32_t c_efn;
    uint64_t c_astadr, c_astprm;
    uint8_t  c_acmode;

    if (!child->compl_armed)
        return;

    parent   = find_task_row(child->compl_parent_pid, child->compl_parent_linux_pid);
    c_efn    = child->compl_efn;
    c_astadr = child->compl_astadr;
    c_astprm = child->compl_astprm;
    c_acmode = child->compl_acmode;

    child->compl_armed = 0;
    if (!child->has_exit_status) {
        child->exit_status     = SS__ABORT;
        child->has_exit_status = 1;
    }
    if (parent)
        spawn_notify_deliver(parent, c_efn, c_astadr, c_astprm, c_acmode);
}

/*
 * Process deletion, the executive's half (rd vms-9f32).
 *
 * The substrate's process-exit hook deletes a process that has ended -- however
 * it ended, whether or not it ever issued a system service -- in three steps:
 *
 *   1. under vms_proc_hash_lock: unlink the row (the ownership claim; its PID
 *      now answers SS$_NONEXPR) and vms_proc_termination_capture() what its
 *      creator must be told;
 *   2. unlocked: release everything the process held (vms_proc_free_claimed:
 *      channels, locks, mailboxes, devices, sockets, LNM$PROCESS ...);
 *   3. under vms_proc_hash_lock again: vms_proc_termination_post_locked() --
 *      the termination record in the creator's PCB and the creator's armed
 *      /NOWAIT completion.
 *
 * So, as on VMS, a creator hears that its subprocess ended only after the
 * subprocess's resources are gone. Both halves are atomic-safe (nothing here
 * sleeps); step 2 is the substrate's and may sleep.
 */
/*
 * One VMS process, several task rows (rd vms-ff24). An image task (CONTINUE)
 * shares its creator's VMS PID: the process's creating row and its image's row
 * end separately, in either order. The process has ended only when its LAST
 * row goes, and its completion is its image's. So, when a row ends while
 * another row of the same VMS PID lives on:
 *   - an image task (its owner is its own process) hands the completion it
 *     recorded to the row that created it; that task's own record to its
 *     creator row is posted as always (DCL reads it by substrate pid);
 *   - the process's creating row (its owner is ANOTHER process) hands the
 *     creator's record and completion on to the surviving row, and posts
 *     nothing: the creator is told once, when the process is gone, with the
 *     image's completion.
 * Called under vms_proc_hash_lock with `victim` already unlinked.
 */
static void vms_proc_hand_on_locked(struct vms_proc *victim, struct vms_termination *t)
{
    struct vms_proc *survivor = find_by_vms_pid(victim->vms_pid);
    const int has = victim->has_exit_status || victim->has_inh_status;
    const uint32_t cond = victim->has_exit_status ? victim->exit_status : victim->inh_status;

    if (!survivor)
        return;
    if (victim->owner_vms_pid == victim->vms_pid) {
        struct vms_proc *creator = find_task_row(victim->vms_pid, victim->owner_linux_pid);
        if (creator && has) {
            creator->inh_status = cond;
            creator->has_inh_status = 1;
        }
        return;
    }
    survivor->owner_vms_pid = victim->owner_vms_pid;
    survivor->owner_linux_pid = victim->owner_linux_pid;
    if (has && !survivor->has_exit_status && !survivor->has_inh_status) {
        survivor->inh_status = cond;
        survivor->has_inh_status = 1;
    }
    if (victim->compl_armed && !survivor->compl_armed) {
        survivor->compl_armed = 1;
        survivor->compl_acmode = victim->compl_acmode;
        survivor->compl_parent_pid = victim->compl_parent_pid;
        survivor->compl_parent_linux_pid = victim->compl_parent_linux_pid;
        survivor->compl_efn = victim->compl_efn;
        survivor->compl_astadr = victim->compl_astadr;
        survivor->compl_astprm = victim->compl_astprm;
    }
    t->handed_on = 1;
}

void vms_proc_termination_capture(struct vms_proc *victim,
                                  struct vms_termination *t)
{
    memset(t, 0, sizeof(*t));
    t->owner_vms_pid    = victim->owner_vms_pid;
    t->vms_pid          = victim->vms_pid;
    t->linux_pid        = (uint32_t)victim->linux_pid;
    t->condition        = victim->has_exit_status ? victim->exit_status
                        : victim->has_inh_status ? victim->inh_status : SS__ABORT;
    t->has_status       = victim->has_exit_status || victim->has_inh_status;
    t->compl_armed      = victim->compl_armed;
    t->compl_acmode     = victim->compl_acmode;
    t->compl_parent_pid = victim->compl_parent_pid;
    t->compl_parent_linux_pid = victim->compl_parent_linux_pid;
    t->owner_linux_pid  = victim->owner_linux_pid;
    t->compl_efn        = victim->compl_efn;
    t->compl_astadr     = victim->compl_astadr;
    t->compl_astprm     = victim->compl_astprm;
    vms_proc_hand_on_locked(victim, t);
    t->term_mbx_unit    = victim->term_mbx_unit;
}

void vms_proc_termination_post_locked(const struct vms_termination *t)
{
    struct vms_proc *owner;

    if (t->handed_on)
        return;                      /* the process lives on in another row */
    owner = t->owner_vms_pid ? find_task_row(t->owner_vms_pid, t->owner_linux_pid) : NULL;

    if (owner) {
        struct vms_termrec *r = &owner->termrec[owner->termrec_next % VMS_TERMREC_MAX];
        owner->termrec_next++;
        r->vms_pid    = t->vms_pid;
        r->linux_pid  = t->linux_pid;
        r->condition  = t->condition;
        r->has_status = t->has_status;
    }
    if (t->compl_armed) {
        struct vms_proc *parent = find_task_row(t->compl_parent_pid, t->compl_parent_linux_pid);
        if (parent)
            spawn_notify_deliver(parent, t->compl_efn, t->compl_astadr,
                                 t->compl_astprm, t->compl_acmode);
    }
}


/*
 * vms_proc_termination_mailbox - the deleted process's termination message
 * into its $CREPRC termination mailbox (rd vms-6d9; struct vms_exec_mbxmsg in
 * vms_ioctl.h). The substrate's exit hook calls it UNLOCKED, after the
 * process's resources are released (step 2) -- the message allocation may
 * sleep. The mailbox's owner is the creator's VMS process; for DCL's image task
 * (VMS_CREPRC_PCB_CONTINUE) that is the image's own VMS PID.
 */
void vms_proc_termination_mailbox(const struct vms_termination *t)
{
    struct vms_exec_mbxmsg msg;

    /* NEGCTL-ANCHORED (cli-wait-no-termination-message) */
    if (t->term_mbx_unit == 0)
        return;
    memset(&msg, 0, sizeof(msg));
    msg.msgtyp     = VMS_EXEC_MBXMSG_TERM;
    msg.has_status = t->has_status;
    msg.finalsts   = t->condition;
    msg.pid        = t->vms_pid;
    msg.task_pid   = t->linux_pid;
    vms_mbx_exec_post(t->term_mbx_unit, t->owner_vms_pid ? t->owner_vms_pid : t->vms_pid,
                      &msg, sizeof(msg), 0);
}

/*
 * vms_proc_ctrly_image - CTRL/Y reached the CLI (rd vms-6d9). The terminal
 * driver has fired the CTRL/Y AST that a task of VMS process `vms_pid` armed
 * (`arming_task`: DCL). On VMS the image runs IN that process, and a CTRL/Y
 * interrupts it whatever the image does (OpenVMS User's Manual, "Interrupting
 * an image": CTRL/Y returns control to DCL and the image can be resumed with
 * CONTINUE). OVMX's image is a second task of the same VMS process (DCL's
 * CONTINUE task, the one with a termination mailbox), so the executive stops
 * it -- with the stop signal the image cannot catch or ignore -- and tells DCL
 * through the task's termination mailbox, where DCL is waiting. An image that
 * armed its OWN CTRL/Y AST is not the CLI's to interrupt: then the arming task
 * is the image, and nothing here applies to it.
 *
 * Not atomic-context safe for the stop on every substrate: called by the
 * terminal driver after its own lock is dropped, where the substrate interrupt
 * is delivered.
 */
void vms_proc_ctrly_image(uint32_t vms_pid, uint32_t arming_task)
{
    struct vms_proc *p;
    exec_task_ref_t *ref = NULL;
    struct vms_exec_mbxmsg msg;
    uint32_t unit = 0, task = 0;
    int bkt;

    if (vms_pid == 0)
        return;
    exec_lock(&vms_proc_hash_lock);
    exec_hash_for_each(vms_proc_hash, bkt, p, hash_node) {
        if (p->vms_pid == vms_pid && p->term_mbx_unit != 0 &&
            (uint32_t)p->linux_pid != arming_task) {
            ref  = p->pid_ref;
            unit = p->term_mbx_unit;
            task = (uint32_t)p->linux_pid;
            break;
        }
    }
    exec_unlock(&vms_proc_hash_lock);
    if (!ref)
        return;
    /* As vms_ioctl_procctl: a PCB deleted after the unlock leaves a ref whose
     * process is gone, which exec_task_signal reports as -ESRCH. */
    (void)exec_task_signal(ref, EXEC_SIG_STOP);
    memset(&msg, 0, sizeof(msg));
    msg.msgtyp   = VMS_EXEC_MBXMSG_CTRLY;
    msg.pid      = vms_pid;
    msg.task_pid = task;
    vms_mbx_exec_post(unit, vms_pid, &msg, sizeof(msg), 1);
}

/*
 * termrec_find - the caller's own termination record for its ended subprocess
 * (by VMS PID, or by Linux pid when vms_pid is 0). Caller holds hash_lock.
 */
static struct vms_termrec *termrec_find(struct vms_proc *proc, uint32_t vms_pid,
                                        uint32_t linux_pid)
{
    unsigned i;

    for (i = 0; i < VMS_TERMREC_MAX; i++) {
        struct vms_termrec *r = &proc->termrec[i];
        if (r->vms_pid == 0)
            continue;
        if (vms_pid ? r->vms_pid == vms_pid : r->linux_pid == linux_pid)
            return r;
    }
    return NULL;
}

/*
 * vms_ioctl_spawn_notify - arm a /NOWAIT subprocess-exit completion (vms-e9a
 * B1). The CALLER is the parent of a subprocess it created via $CREPRC /
 * LIB$SPAWN/NOWAIT; it registers the efn/astadr/astprm completion notification
 * on the CHILD's PCB, and vms_ioctl_setexit() delivers it when the child records
 * its exit. See struct vms_spawn_notify_args in vms_ioctl.h for the contract.
 *
 * The AST, when it later runs, runs in the PARENT at the parent's CURRENT
 * access mode -- captured here, exactly as $DCLAST queues at the caller's mode.
 */
long vms_ioctl_spawn_notify(struct vms_proc *proc, unsigned long arg)
{
    struct vms_spawn_notify_args args;
    struct vms_proc *child;
    uint8_t acmode;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    exec_lock(&proc->mode_lock);
    acmode = proc->current_mode;
    exec_unlock(&proc->mode_lock);

    /* An out-of-range event flag is an illegal request (matches $SETEF). */
    if (args.efn != VMS_EF_NONE && args.efn >= 128) {
        args.status = SS__ILLEFC;
        goto out;
    }


    exec_lock(&vms_proc_hash_lock);
    child = find_by_vms_pid(args.child_vms_pid);
    if (!child) {
        /* Already deleted. If it was the caller's own subprocess, its
         * termination record is here: it has completed, so the completion is
         * delivered now (rd vms-9f32) -- never a lost notification. */
        if (termrec_find(proc, args.child_vms_pid, 0)) {
            spawn_notify_deliver(proc, args.efn, args.astadr, args.astprm, acmode);
            args.completed = 1;
            exec_unlock(&vms_proc_hash_lock);
            args.status = SS__NORMAL;
            goto out;
        }
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NONEXPR;
        goto out;
    }
    /* Arming a completion on another process is AUTHORIZED, NOT FREE -- the same
     * GROUP/WORLD gate $WAKE and $GETJPI use (vms_proc_may_read). A subprocess
     * the caller created is in the caller's own UIC group, so this passes for
     * the intended use; a cross-group arm is refused, exactly as a cross-group
     * $WAKE is. */
    if (!vms_proc_may_read(proc, child)) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NOPRIV;
        goto out;
    }

    if (child->has_exit_status) {
        /* The subprocess finished before the parent got here: deliver the
         * completion NOW, to the parent (the caller), so this race never drops a
         * notification. Nothing is stored -- there is nothing left to wait for. */
        spawn_notify_deliver(proc, args.efn, args.astadr, args.astprm, acmode);
        args.completed = 1;
    } else {
        /* Record the request on the CHILD; vms_ioctl_setexit delivers it when
         * the child records its exit status. One-shot; a re-arm overwrites. */
        child->compl_armed      = 1;
        child->compl_acmode     = acmode;
        child->compl_parent_pid = proc->vms_pid;
        child->compl_parent_linux_pid = (uint32_t)proc->linux_pid;
        child->compl_efn        = args.efn;
        child->compl_astadr     = args.astadr;
        child->compl_astprm     = args.astprm;
        args.completed = 0;
    }
    exec_unlock(&vms_proc_hash_lock);
    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/* C-facility C$_EXIT range: (cond & ~control & ~severity) = 0x0035A000 + (n << 3),
 * n = 1..255 (see vms_ioctl_setexit). */
static uint32_t vms_cond_posix_exit_code(uint32_t cond)
{
    uint32_t m = cond & 0x0FFFFFF8u;
    if (m >= 0x0035A008u && m <= 0x0035A7F8u)
        return (m - 0x0035A000u) >> 3;
    return (cond & VMS_STS_M_SUCCESS) ? 0u : 1u;
}

/*
 * vms_ioctl_setexit - record `condition` as the caller's image completion
 * $STATUS and report the derived success/severity + POSIX exit code.
 *
 * This does NOT itself terminate the Linux task: in the OVMX activation
 * model the image is a distinct task IMGACT execs, and the actual image
 * exit is the exit_group(2) IMGACT issues immediately after this call with
 * the returned exit_code. What the executive owns -- and what makes the
 * status a fact the invoking CLI can read rather than a value only the
 * exiting image saw -- is the recorded completion status in the PCB.
 *
 * Self-targeted: a process records its OWN completion status, exactly as
 * SYS$EXIT sets the status of the image that called it. There is no
 * "record another process's exit status" service (Rule 10: unmatched, so
 * unoffered).
 */
long vms_ioctl_setexit(struct vms_proc *proc, unsigned long arg)
{
    struct vms_exit_args args;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    exec_lock(&vms_proc_hash_lock);
    proc->exit_status = args.condition;
    proc->has_exit_status = 1;
    /*
     * /NOWAIT spawn completion (vms-e9a B1): if a parent armed a completion on
     * this subprocess (VMS_IOCTL_SPAWN_NOTIFY), deliver it now -- set the
     * parent's event flag and queue its completion AST -- as an indivisible part
     * of recording the exit, under the SAME hash_lock. Holding hash_lock across
     * the lookup + delivery keeps the parent PCB alive through it (as
     * vms_ioctl_wake relies on for its target). One-shot: compl_armed is cleared
     * as it fires. A parent that has since exited (find returns NULL) simply has
     * nothing to notify -- no fabrication, no hang.
     */
    if (proc->compl_armed) {
        struct vms_proc *parent = find_task_row(proc->compl_parent_pid, proc->compl_parent_linux_pid);
        uint32_t c_efn    = proc->compl_efn;
        uint64_t c_astadr = proc->compl_astadr;
        uint64_t c_astprm = proc->compl_astprm;
        uint8_t  c_acmode = proc->compl_acmode;

        proc->compl_armed = 0;
        if (parent)
            spawn_notify_deliver(parent, c_efn, c_astadr, c_astprm, c_acmode);
    }
    exec_unlock(&vms_proc_hash_lock);

    args.success  = (uint8_t)(args.condition & VMS_STS_M_SUCCESS);
    args.severity = (uint8_t)(args.condition & VMS_STS_M_SEVERITY);
    /* The Linux-side echo of the status (the full condition value remains
     * the authoritative $STATUS): what a DEC C parent's wait()/waitpid()
     * reports as WEXITSTATUS, since that wait is the substrate's. A C RTL
     * exit status -- the C-facility condition DEC C __posix_exit(n) and the
     * GCC start-up's return-from-main build, %X0035A001 + (n << 3), with n = 1
     * an inhibited error %X1035A00A (oracle: vms-599,
     * tests/lab/captures/decc-exit-alpha-20261021) -- gives back n, which is
     * what GCC's driver reads from cc1/as/ld on a VMS host (vms-5b3). Any
     * other condition: 0 when the success bit is set, else 1. */
    args.exit_code = vms_cond_posix_exit_code(args.condition);
    args.status = SS__NORMAL;

    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_getexit - read back a process's recorded image completion
 * $STATUS. SEL_SELF is the invoking CLI reading the status of the image it
 * just ran (the authentic $STATUS path); SEL_PID is an authorized reader
 * observing another process's completion status, gated by
 * vms_proc_may_read() exactly like $GETJPI (SS$_NOPRIV, no data, when
 * refused). has_exited is 0 when no image has recorded a status, so a
 * reader never has to read "not exited" out of a zero condition value.
 */
long vms_ioctl_getexit(struct vms_proc *proc, unsigned long arg)
{
    struct vms_getexit_args args;
    struct vms_proc *target;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;


    exec_lock(&vms_proc_hash_lock);
    switch (args.select) {
    case VMS_JPI_SEL_SELF:
        target = proc;
        break;
    case VMS_JPI_SEL_PID:
        target = find_by_vms_pid(args.vms_pid);
        break;
    case VMS_JPI_SEL_LINUX_PID:
        /* By backing Linux pid (vms-707): the args' vms_pid field carries the
         * Linux pid here. RUN reads its fork()+execve() child's true $STATUS
         * this way -- the child shares DCL's VMS PID, so only the Linux pid
         * names its PCB row unambiguously. */
        target = find_by_linux_pid(args.vms_pid);
        break;
    default:
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__BADPARAM;
        goto out;
    }

    if (!target) {
        /* The process no longer exists. Only its CREATOR may learn how it
         * ended, once, from the termination record rundown left in the
         * creator's own PCB (rd vms-9f32); to anyone else it is SS$_NONEXPR,
         * as on VMS. */
        struct vms_termrec *r = (args.select == VMS_JPI_SEL_SELF) ? NULL
            : termrec_find(proc, args.select == VMS_JPI_SEL_PID ? args.vms_pid : 0,
                           args.select == VMS_JPI_SEL_LINUX_PID ? args.vms_pid : 0);
        if (r) {
            args.condition  = r->condition;
            args.has_exited = r->has_status;
            memset(r, 0, sizeof(*r));          /* read once */
            exec_unlock(&vms_proc_hash_lock);
            args.success  = (uint8_t)(args.condition & VMS_STS_M_SUCCESS);
            args.severity = (uint8_t)(args.condition & VMS_STS_M_SEVERITY);
            args.status   = SS__NORMAL;
            goto out;
        }
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NONEXPR;
        goto out;
    }

    if (!vms_proc_may_read(proc, target)) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NOPRIV;
        goto out;
    }

    args.condition  = target->exit_status;
    args.has_exited = target->has_exit_status;
    if (!target->has_exit_status && args.select == VMS_JPI_SEL_PID) {
        /* Another process's completion is its image's, which may be recorded
         * on another of its task rows (rd vms-ff24). */
        struct vms_proc *row;
        int bkt;

        exec_hash_for_each(vms_proc_hash, bkt, row, hash_node) {
            if (row->vms_pid == target->vms_pid && row->has_exit_status) {
                args.condition  = row->exit_status;
                args.has_exited = 1;
                break;
            }
        }
    }
    exec_unlock(&vms_proc_hash_lock);

    args.success  = (uint8_t)(args.condition & VMS_STS_M_SUCCESS);
    args.severity = (uint8_t)(args.condition & VMS_STS_M_SEVERITY);
    args.status   = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_setcli - record the caller's CLI invocation context: the
 * cliflag (was this a CLI/DCL invocation) and the invoking command line.
 * The invoking CLI (DCL) calls this; every image it then activates
 * inherits the context from the CLI's PCB at REGISTER_CONTINUE time
 * (vms_proc_continue_identity), so an image reads its invoking command
 * line from the executive, never from a Linux env var (INV-6).
 *
 * Self-targeted -- a process records its OWN context. A zero cliflag with
 * a zero length is the legitimate "no CLI" state.
 */
long vms_ioctl_setcli(struct vms_proc *proc, unsigned long arg)
{
    struct vms_setcli_args args;
    uint16_t len;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    /* Trust-boundary check on an untrusted length: the executive must
     * never copy more than the buffer it was handed, and must keep room
     * for the NUL it terminates with. */
    len = args.length;
    if (len >= VMS_CLI_CMDLINE_SIZE) {
        args.status = SS__BADPARAM;
        goto out;
    }

    exec_lock(&vms_proc_hash_lock);
    proc->cli_present = args.cliflag ? 1 : 0;
    proc->cli_length  = len;
    memcpy(proc->cli_command, args.command, len);
    proc->cli_command[len] = '\0';
    exec_unlock(&vms_proc_hash_lock);

    args.status = SS__NORMAL;

out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_dfprot - $SETDFPROT: store and/or read the caller's OWN default file
 * protection. Self-targeted. The executive owns the value (it is not a userspace cache):
 * a later image or subprocess inherits it at REGISTER_CONTINUE time, so a protection set
 * by DCL is the one every program it runs sees.
 */
long vms_ioctl_dfprot(struct vms_proc *proc, unsigned long arg)
{
    struct vms_dfprot_args args;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    exec_lock(&vms_proc_hash_lock);
    args.oldprot = proc->dfprot_set ? proc->dfprot : VMS_DFPROT_INITIAL;
    if (args.set) {
        proc->dfprot = (uint16_t)(args.newprot & 0xFFFFu);
        proc->dfprot_set = 1;
    }
    exec_unlock(&vms_proc_hash_lock);
    args.status = SS__NORMAL;

    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_ddir - $SETDDIR: store and/or read the caller's OWN default
 * directory (rd vms-872). Self-targeted; the executive owns the value, so an
 * image or subprocess inherits it at REGISTER_CONTINUE and RMS in that image
 * completes a relative file specification in the directory DCL set. An
 * over-long or unterminated newdir is refused (SS$_BADPARAM), never clipped.
 */
long vms_ioctl_ddir(struct vms_proc *proc, unsigned long arg)
{
    struct vms_ddir_args args;
    size_t n;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    if (args.set) {
        n = strnlen(args.newdir, sizeof(args.newdir));
        if (n == 0 || n >= sizeof(args.newdir)) {
            memset(args.olddir, 0, sizeof(args.olddir));
            args.status = SS__BADPARAM;
            goto out;
        }
    }
    exec_lock(&vms_proc_hash_lock);
    memcpy(args.olddir, proc->ddir, sizeof(args.olddir));
    args.olddir[sizeof(args.olddir) - 1] = '\0';
    if (args.set) {
        memset(proc->ddir, 0, sizeof(proc->ddir));
        memcpy(proc->ddir, args.newdir, strnlen(args.newdir, sizeof(proc->ddir) - 1));
    }
    exec_unlock(&vms_proc_hash_lock);
    args.status = SS__NORMAL;
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_pprop - $SET_PROCESS_PROPERTIESW (rd vms-b9c): the caller's OWN
 * file-name parse style. Self-targeted; the executive owns the value, so every
 * image the process runs (RMS reading it on each $PARSE) sees the style DCL
 * set. PARSE_STYLE_PERM stores the permanent style and the current image's;
 * PARSE_STYLE_TEMP the current image's only. oldvalue is the property's value
 * before the call. Any other property or value: SS$_BADPARAM, nothing stored.
 */
long vms_ioctl_pprop(struct vms_proc *proc, unsigned long arg)
{
    struct vms_pprop_args args;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    if ((args.property != VMS_PPROP_PARSE_STYLE_PERM &&
         args.property != VMS_PPROP_PARSE_STYLE_TEMP) ||
        (args.set && args.value != VMS_PARSE_STYLE_TRADITIONAL &&
         args.value != VMS_PARSE_STYLE_EXTENDED)) {
        args.status = SS__BADPARAM;
        goto out;
    }
    exec_lock(&vms_proc_hash_lock);
    if (args.property == VMS_PPROP_PARSE_STYLE_PERM) {
        args.oldvalue = proc->parse_style_perm;
        if (args.set) {
            proc->parse_style_perm  = (uint8_t)args.value;
            proc->parse_style_image = (uint8_t)args.value;
        }
    } else {
        args.oldvalue = proc->parse_style_image;
        if (args.set)
            proc->parse_style_image = (uint8_t)args.value;
    }
    exec_unlock(&vms_proc_hash_lock);
    args.status = SS__NORMAL;
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_lgi - the login data LOGINOUT leaves for the CLI (rd vms-838b).
 *
 * On VMS DCL learns that it is starting a login -- and the account's CAPTIVE /
 * DISCTLY flags and its login command file -- from the process LOGINOUT built,
 * never from an argument list. LOGINOUT writes that state in kernel mode while
 * it logs the process in. SET is therefore gated exactly as SETIDENT is: CMKRNL
 * enabled, in a LOGIN process, before the image after LOGINOUT runs. An image
 * cannot write its own login data -- so a captive account's DCL cannot be told
 * it is not captive. GET reads the caller's own; a process LOGINOUT did not log
 * in reads flags 0 (a plain, non-login CLI).
 */
long vms_ioctl_lgi(struct vms_proc *proc, unsigned long arg)
{
    struct vms_lgi_args args;
    size_t i;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    if (args.op == VMS_LGI_OP_GET) {
        exec_lock(&proc->mode_lock);
        args.flags     = proc->lgi_flags;
        args.uaf_flags = proc->lgi_uaf_flags;
        memcpy(args.lgicmd, proc->lgi_cmd, VMS_LGICMD_SIZE);
        exec_unlock(&proc->mode_lock);
        args.status = SS__NORMAL;
        goto out;
    }
    if (args.op != VMS_LGI_OP_SET || (args.flags & ~VMS_LGI_F_LOGIN) != 0) {
        args.status = SS__BADPARAM;
        goto out;
    }
    /* The spec must be NUL-terminated inside the buffer. */
    for (i = 0; i < VMS_LGICMD_SIZE && args.lgicmd[i] != '\0'; i++)
        ;
    if (i == VMS_LGICMD_SIZE) {
        args.status = SS__BADPARAM;
        goto out;
    }
    exec_lock(&proc->mode_lock);
    /* NEGCTL-ANCHORED (lgi-set-outside-login) */
    if (vms_prot_require_priv(proc->cur_privs, VMS_PRV_M_CMKRNL) != SS__NORMAL ||
        proc->login_images == 0) {
        exec_unlock(&proc->mode_lock);
        args.status = SS__NOPRIV;
        goto out;
    }
    proc->lgi_flags     = args.flags;
    proc->lgi_uaf_flags = args.uaf_flags;
    memset(proc->lgi_cmd, 0, VMS_LGICMD_SIZE);
    memcpy(proc->lgi_cmd, args.lgicmd, i);
    exec_unlock(&proc->mode_lock);
    args.status = SS__NORMAL;
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_rights - the process rights list (rd vms-7d5a): $GRANTID / $REVOKID
 * add / remove an identifier, LIST reads it. GRANT and REVOKE need CMKRNL, as on
 * OpenVMS ($GRANTID with every privilege disabled is SS$_NOPRIV, the V7.3 / V8.4
 * probe docs/oracle/semantics/rights); the target is the caller (pid 0 or its own)
 * or another process by VMS pid. GRANT: SS$_WASCLR if the identifier was not held
 * (added), SS$_WASSET if it was (attributes replaced); REVOKE the reverse. A full
 * list refuses a new identifier with SS$_INSFMEM rather than dropping one.
 */
long vms_ioctl_rights(struct vms_proc *proc, unsigned long arg)
{
    struct vms_rights_args args;
    struct vms_proc *t;
    uint32_t i;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;
    if (args.op != VMS_RIGHTS_OP_GRANT && args.op != VMS_RIGHTS_OP_REVOKE &&
        args.op != VMS_RIGHTS_OP_LIST) {
        args.status = SS__BADPARAM;
        goto out;
    }
    if (args.op != VMS_RIGHTS_OP_LIST && !(proc->cur_privs & VMS_PRV_M_CMKRNL)) {
        args.status = SS__NOPRIV;
        goto out;
    }
    exec_lock(&vms_proc_hash_lock);
    t = (args.pid == 0 || args.pid == proc->vms_pid) ? proc : find_by_vms_pid(args.pid);
    if (!t) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NONEXPR;
        goto out;
    }
    for (i = 0; i < t->rights_n && i < VMS_RIGHTS_MAX; i++)
        if (t->rights_id[i] == args.id)
            break;
    switch (args.op) {
    case VMS_RIGHTS_OP_GRANT:
        if (i < t->rights_n) {
            uint32_t old = t->rights_attr[i];
            t->rights_attr[i] = args.attrib;
            args.attrib = old;
            args.status = SS__WASSET;
        } else if (t->rights_n >= VMS_RIGHTS_MAX) {
            args.status = SS__INSFMEM;
        } else {
            t->rights_id[t->rights_n] = args.id;
            t->rights_attr[t->rights_n] = args.attrib;
            t->rights_n++;
            args.attrib = 0;
            args.status = SS__WASCLR;
        }
        break;
    case VMS_RIGHTS_OP_REVOKE:
        if (i < t->rights_n) {
            args.attrib = t->rights_attr[i];
            for (; i + 1 < t->rights_n; i++) {
                t->rights_id[i] = t->rights_id[i + 1];
                t->rights_attr[i] = t->rights_attr[i + 1];
            }
            t->rights_n--;
            args.status = SS__WASSET;
        } else {
            args.status = SS__WASCLR;
        }
        break;
    default:
        args.count = t->rights_n;
        for (i = 0; i < t->rights_n && i < VMS_RIGHTS_MAX; i++) {
            args.ids[i] = t->rights_id[i];
            args.attrs[i] = t->rights_attr[i];
        }
        args.status = SS__NORMAL;
        break;
    }
    exec_unlock(&vms_proc_hash_lock);
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_getcli - read the caller's OWN CLI invocation context. This is
 * the source behind IMGACT's imgact_query_cli_context() (cliflag) and
 * imgact_cli_get_command_line() (the command line): an image asks the
 * executive for the context it inherited from its invoking CLI. Self only
 * -- an image reads its own invoking command line, not another process's.
 */
long vms_ioctl_getcli(struct vms_proc *proc, unsigned long arg)
{
    struct vms_getcli_args args;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    exec_lock(&vms_proc_hash_lock);
    args.cliflag = proc->cli_present;
    args.length  = proc->cli_length;
    memcpy(args.command, proc->cli_command, VMS_CLI_CMDLINE_SIZE);
    exec_unlock(&vms_proc_hash_lock);
    args.command[VMS_CLI_CMDLINE_SIZE - 1] = '\0';
    args.status = SS__NORMAL;

    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_pri - a process's base priority ($SETPRI / $GETJPI JPI$_PRIB, vms-768).
 *
 * Observed on OpenVMS VAX V7.3 (docs/oracle/semantics/privchk): $SETPRI below or
 * up to the authorized priority sets it; above it, without ALTPRI, the call
 * succeeds and the priority becomes the authorized one; with ALTPRI it is set as
 * asked. The previous base priority is returned either way. Another process is
 * reached under the same gate as $WAKE / $GETJPI (vms_proc_may_read).
 */
long vms_ioctl_pri(struct vms_proc *proc, unsigned long arg)
{
    struct vms_pri_args args;
    struct vms_proc *t;
    uint32_t base, pri;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;
    if (args.op != VMS_PRI_OP_GET && args.op != VMS_PRI_OP_SET) {
        args.status = SS__BADPARAM;
        goto out;
    }
    exec_lock(&vms_proc_hash_lock);
    t = (args.pid == 0 || args.pid == proc->vms_pid) ? proc : find_by_vms_pid(args.pid);
    if (!t) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NONEXPR;
        goto out;
    }
    if (t != proc && !vms_proc_may_read(proc, t)) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NOPRIV;
        goto out;
    }
    base = t->pri_set ? t->pri_base : VMS_PRI_DEFAULT;
    args.prev = base;
    args.authpri = VMS_PRI_DEFAULT;
    if (args.op == VMS_PRI_OP_SET) {
        pri = args.pri > 31u ? 31u : args.pri;
        /* NEGCTL-ANCHORED (pri-altpri-not-checked): above the authorized
         * priority only with ALTPRI. */
        if (pri > args.authpri && !(proc->cur_privs & VMS_PRV_M_ALTPRI))
            pri = args.authpri;
        t->pri_base = (uint8_t)pri;
        t->pri_set = 1;
        args.pri = pri;
    } else {
        args.pri = base;
    }
    exec_unlock(&vms_proc_hash_lock);
    args.status = SS__NORMAL;
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * The SYSGEN PQL_DPGFLQUOTA / PQL_MPGFLQUOTA pair (rd vms-89dd8), loaded by
 * STARTUP.EXE from OVMXVMSSYS.PAR through VMS_IOCTL_PQL_LOAD. The executive has
 * no default of its own: pql_loaded == 0 means "never told". Guarded by
 * vms_proc_hash_lock.
 */
static uint32_t pql_dpgflquota, pql_mpgflquota;
static int pql_loaded;

long vms_ioctl_pql_load(struct vms_proc *proc, unsigned long arg)
{
    struct vms_pql_load_args args;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;
    if (args.flags & ~VMS_PQL_LOAD_F_CLEAR) {
        args.status = SS__BADPARAM;
    } else if (!(proc->cur_privs & VMS_PRV_M_CMKRNL)) {
        args.status = SS__NOPRIV;
    } else {
        exec_lock(&vms_proc_hash_lock);
        if (args.flags & VMS_PQL_LOAD_F_CLEAR) {
            pql_loaded = 0;
            pql_dpgflquota = pql_mpgflquota = 0;
        } else {
            pql_dpgflquota = args.dpgflquota;
            pql_mpgflquota = args.mpgflquota;
            pql_loaded = 1;
        }
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NORMAL;
    }
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_creprc_pcb - $CREPRC's creator creates the new process's PCB
 * (rd vms-c43, design note 3.1). The caller is the creator; the target is a
 * task it forked and is holding before exec. A DETACHED identity is the one
 * the creator may give: SETPRV, or exactly its own user name and UIC with a
 * subset of its authorized privileges (the creation ticket's rule). The
 * substrate verifies the parentage and creates the row (vms_proc_create_for).
 * CONTINUE (rd vms-e50) is DCL's image task: the same VMS process as its
 * creator -- its VMS PID, identity and process name -- so it needs no
 * authorization beyond being the caller's own child.
 */
long vms_ioctl_creprc_pcb(struct vms_proc *proc, unsigned long arg)
{
    struct vms_creprc_pcb_args args;
    int detached;
    bool ok;

    uint32_t kind;
    int login, given, network;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;
    args.username[VMS_USERNAME_SIZE - 1] = '\0';
    args.vms_pid = 0;
    kind  = VMS_CREPRC_PCB_KIND(args.flags);
    login = (args.flags & VMS_CREPRC_PCB_F_LOGIN) != 0;
    given = (args.flags & VMS_CREPRC_PCB_F_IDENTITY) != 0;
    network = (args.flags & VMS_CREPRC_PCB_F_NETWORK) != 0;
    if ((args.flags & ~(0xFFu | VMS_CREPRC_PCB_F_LOGIN | VMS_CREPRC_PCB_F_IDENTITY |
                        VMS_CREPRC_PCB_F_NETWORK | VMS_CREPRC_PCB_F_QUOTA)) != 0 ||
        (network && kind != VMS_CREPRC_PCB_DETACHED) ||
        (kind != VMS_CREPRC_PCB_SUBPROCESS && kind != VMS_CREPRC_PCB_DETACHED &&
         kind != VMS_CREPRC_PCB_CONTINUE) ||
        (login && kind == VMS_CREPRC_PCB_CONTINUE) ||
        (given && kind != VMS_CREPRC_PCB_SUBPROCESS)) {
        args.status = SS__BADPARAM;
        goto out;
    }
    detached = kind == VMS_CREPRC_PCB_DETACHED;
    if (detached || given) {
        if (!username_is_valid(args.username)) {
            args.status = SS__IVLOGNAM;
            goto out;
        }
        exec_lock(&proc->mode_lock);
        /* NEGCTL-ANCHORED (creprc-pcb-identity-unchecked) */
        ok = (proc->cur_privs & VMS_PRV_M_SETPRV) != 0 ||
             ((args.privs & ~proc->perm_privs) == 0 &&
              args.uic == proc->uic &&
              strncmp(proc->username, args.username, VMS_USERNAME_SIZE) == 0);
        exec_unlock(&proc->mode_lock);
        if (!ok) {
            args.status = SS__NOPRIV;
            goto out;
        }
    }
    /* The termination mailbox (rd vms-6d9): one the creator holds a channel
     * to, or none. */
    if (args.mbxunt != 0 && !vms_mbx_proc_holds_unit(proc, args.mbxunt)) {
        args.status = SS__NOSUCHDEV;
        goto out;
    }
    args.status = vms_proc_create_for(proc, args.child_pid, kind, args.username,
                                      args.uic, args.privs, &args.vms_pid);
    if ((args.status & 1) && args.mbxunt != 0) {
        struct vms_proc *np;

        exec_lock(&vms_proc_hash_lock);
        np = find_by_linux_pid(args.child_pid);
        if (np)
            np->term_mbx_unit = args.mbxunt;
        exec_unlock(&vms_proc_hash_lock);
    }
    /* A LOGIN process (rd vms-a2c): SETIDENT is allowed in it while the task
     * that is becoming LOGINOUT, and LOGINOUT's own image, run -- two image
     * activations' worth (vms_proc_image_activated counts them down). A
     * subprocess with a GIVEN identity ($CREPRC uic/prvadr) takes it now,
     * from the executive, instead of stamping it itself. */
    if ((args.status & 1) && (login || given || network ||
                              (args.flags & VMS_CREPRC_PCB_F_QUOTA))) {
        struct vms_proc *np;

        exec_lock(&vms_proc_hash_lock);
        np = find_by_linux_pid(args.child_pid);
        if (np && login)
            np->login_images = 2;
        /* A network object's server (PRC$M_NETWRK): its JPI$_MODE is NETWORK,
         * as the executive says, never a guess from its missing terminal. */
        if (np && network)
            np->network = 1;
        /* The quota list ($CREPRC "quota", rd vms-89dd8): the EXECUTIVE sources
         * the new process's PGFLQUOTA -- the listed PQL$_PGFLQUOTA, else the
         * SYSGEN default PQL_DPGFLQUOTA -- clamped up to PQL_MPGFLQUOTA, and
         * marks the block sourced so va_quota_check enforces it. The other
         * limits are the creator's when it has a sourced block (a subprocess
         * shares its job's limits), otherwise left zero/unsourced. The child
         * has not been released yet, so nothing runs against the block. */
        /* NEGCTL-ANCHORED (creprc-quota-list-ignored) */
        if (np && (args.flags & VMS_CREPRC_PCB_F_QUOTA)) {
            uint32_t pg = args.pgflquota;
            uint32_t dpg, mpg;
            int loaded;

            /* vms_proc_hash_lock is held here; it also guards the pair. */
            dpg = pql_dpgflquota;
            mpg = pql_mpgflquota;
            loaded = pql_loaded;
            /* NEGCTL-ANCHORED (creprc-pql-default-hardcoded) */
            if (loaded) {
                if (pg == 0)
                    pg = dpg;
                if (pg < mpg)
                    pg = mpg;
                if (proc->quota_valid)
                    np->quota = proc->quota;
                np->quota.pgflquota = pg;
                np->quota_valid = 1;
            }
            /* else: no SYSGEN state was ever loaded -- no invented value, the
             * child stays unsourced as before. */
        }
        exec_unlock(&vms_proc_hash_lock);
        if (np && given)
            vms_proc_apply_ticket_identity(np, args.username, args.uic, args.privs);
    }
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_procctl - $DELPRC / $FORCEX / $SUSPND / $RESUME on a process, by the
 * executive (rd vms-8e9).
 *
 * The executive resolves the target by VMS pid (0 = the caller), authorizes by
 * the caller's VMS privileges alone -- self always; another process in the
 * caller's UIC group needs GROUP or WORLD, one outside it WORLD (OpenVMS DCL
 * Dictionary, STOP; the same rule sys$delprc applied in userspace before) --
 * and delivers the signal to the target's task itself. A caller's substrate
 * identity plays no part, so a VMS process on its own substrate uid can stop
 * another with GROUP/WORLD, and nothing else can.
 */
long vms_ioctl_procctl(struct vms_proc *proc, unsigned long arg)
{
    struct vms_procctl_args args;
    struct vms_proc *t;
    exec_task_ref_t *ref;
    int sig, rc;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;
    switch (args.op) {
    case VMS_PROCCTL_DELPRC: sig = EXEC_SIG_TERM;  break;
    case VMS_PROCCTL_FORCEX: sig = EXEC_SIG_FORCE; break;
    case VMS_PROCCTL_SUSPND: sig = EXEC_SIG_STOP;  break;
    case VMS_PROCCTL_RESUME: sig = EXEC_SIG_CONT;  break;
    default:
        args.status = SS__BADPARAM;
        goto out;
    }
    exec_lock(&vms_proc_hash_lock);
    t = (args.pid == 0 || args.pid == proc->vms_pid) ? proc : find_by_vms_pid(args.pid);
    if (!t) {
        exec_unlock(&vms_proc_hash_lock);
        args.status = SS__NONEXPR;
        goto out;
    }
    if (t != proc) {
        int same_group = (t->uic >> 16) == (proc->uic >> 16);
        uint64_t need = same_group ? (VMS_PRV_M_GROUP | VMS_PRV_M_WORLD)
                                   : VMS_PRV_M_WORLD;
        /* NEGCTL-ANCHORED (procctl-privilege-not-checked) */
        if (!(proc->cur_privs & need)) {
            exec_unlock(&vms_proc_hash_lock);
            args.status = SS__NOPRIV;
            goto out;
        }
    }
    ref = t->pid_ref;
    exec_unlock(&vms_proc_hash_lock);
    /* The pid_ref is held by the PCB; a PCB deleted after the unlock leaves a
     * ref whose process is gone, which exec_task_signal reports as -ESRCH. */
    rc = exec_task_signal(ref, sig);
    args.status = rc == 0 ? SS__NORMAL : SS__NONEXPR;
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_ioctl_brkauth - may the caller $BRKTHRU to every terminal / every user
 * (vms-768)? Those send types need OPER: SS$_NOOPER without it (OpenVMS VAX
 * V7.3, docs/oracle/semantics/privchk). Any other send type is the caller's own
 * business here.
 */
long vms_ioctl_brkauth(struct vms_proc *proc, unsigned long arg)
{
    struct vms_brkauth_args args;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;
    args.status = SS__NORMAL;
    /* NEGCTL-ANCHORED (brk-oper-not-checked) */
    if ((args.sndtyp == 3u || args.sndtyp == 4u) && !(proc->cur_privs & VMS_PRV_M_OPER))
        args.status = SS__NOOPER;
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}


/* ================================================================
 * Substrate identity (rd vms-ac48, epic vms-8e6).
 *
 * Nothing in OVMX runs as substrate root, and a VMS process's power comes only
 * from the executive. So the substrate identity a process runs under carries
 * no VMS meaning at all: the executive gives every VMS process its own uid
 * (== gid) from a dedicated range, OVMX_SUBST_UID_BASE.. -- never 0, never the
 * UIC -- and the process becomes it through the executive (BECOME), needing no
 * substrate privilege. One uid per VMS process keeps the substrate's same-uid
 * powers (signals, ptrace, /proc) from reaching another VMS process.
 * ================================================================ */
static uint32_t vms_subst_next;

/* Under vms_proc_hash_lock: a range uid no live PCB holds. 0 if none free. */
static uint32_t subst_uid_alloc_locked(void)
{
    for (uint32_t n = 0; n < OVMX_SUBST_UID_SPAN; n++) {
        uint32_t cand = OVMX_SUBST_UID_BASE + (vms_subst_next++ % OVMX_SUBST_UID_SPAN);
        struct vms_proc *p;
        int bkt, taken = 0;
        exec_hash_for_each(vms_proc_hash, bkt, p, hash_node) {
            if (p->subst_uid == cand) {
                taken = 1;
                break;
            }
        }
        if (!taken)
            return cand;
    }
    return 0;
}


long vms_ioctl_substrate_id(struct vms_proc *proc, unsigned long arg)
{
    struct vms_substrate_id_args args;
    uint32_t uid;

    memset(&args, 0, sizeof(args));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;
    if (args.op != VMS_SUBST_OP_GET && args.op != VMS_SUBST_OP_BECOME) {
        args.status = SS__BADPARAM;
        goto out;
    }
    exec_lock(&vms_proc_hash_lock);
    if (proc->subst_uid == 0)
        proc->subst_uid = subst_uid_alloc_locked();
    uid = proc->subst_uid;
    exec_unlock(&vms_proc_hash_lock);
    if (uid == 0) {
        args.status = SS__INSFMEM;
        goto out;
    }
    args.uid = uid;
    args.status = SS__NORMAL;
    if (args.op == VMS_SUBST_OP_BECOME && exec_become_substrate_id(uid) != 0)
        args.status = SS__ABORT;
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/* ================================================================
 * The $CREPRC creation record (rd vms-416d).
 *
 * $CREPRC's creator and the task it forked synchronise through THIS executive
 * object, never through a host pipe. On VMS the executive creates the process
 * and $CREPRC returns once it exists; OVMX creates it with fork(), so the two
 * halves meet here:
 *
 *   creator  OPEN                       -> a record, owned by the creator
 *   task     ARRIVE(rec)                 the task that will run the image (the
 *                                        fork child; for PRC$M_DETACH the
 *                                        grandchild) names ITSELF -- the
 *                                        executive reads its substrate pid off
 *                                        the calling task, nothing is
 *                                        self-reported -- and waits
 *   creator  ACCEPT(rec, watch)          waits for the arrival (or the watched
 *                                        fork child's death: nothing arrives),
 *                                        then VMS_IOCTL_CREPRC_PCB for it
 *   creator  ANSWER(rec, status, pid)    the PCB status + VMS PID wake the task
 *   intermed HOLD(rec, watch)            the detach intermediate stays alive,
 *                                        linking creator and grandchild (the
 *                                        PCB's parentage rule), until the
 *                                        answer -- or the grandchild's death
 *   task     REPORT(rec, status)         after naming / terminal binding, the
 *                                        task's creation status
 *   creator  RESULT(rec)                 waits for the report, or the task's
 *                                        death before it (OVMX$_PRCLOST)
 *   creator  CLOSE(rec)
 *
 * ARRIVE and HOLD are the only executive calls a task with no PCB may make
 * besides ESTABLISH_SYSTEM; neither makes it a row (rd vms-2a5): the row is
 * the creator's VMS_IOCTL_CREPRC_PCB. Every wait ends on its predicate, on the
 * death of the party it waits for (exec_pid_running, re-checked every
 * CREPRC_SYNC_POLL_MS), or on a signal (-EINTR; the caller re-issues the op,
 * which is idempotent). A creator that dies leaves its record to be swept by
 * the next OPEN; a task waiting on it is released with SS$_ABORT.
 * ================================================================ */

#define CREPRC_SYNC_SLOTS   128u
#define CREPRC_SYNC_POLL_MS 50u

#define CRS_ARRIVED   0x01u
#define CRS_ANSWERED  0x02u
#define CRS_REPORTED  0x04u
#define CRS_ABANDONED 0x08u     /* the task (or its intermediate's grandchild)
                                 * died before arriving */

struct creprc_sync_rec {
    uint32_t gen;               /* 0 = free; id = gen << 8 | slot */
    uint32_t creator;           /* creator's substrate pid */
    uint32_t task;              /* arrived task's substrate pid */
    uint32_t state;             /* CRS_* */
    uint32_t pcb_status, vms_pid, report;
};

static struct creprc_sync_rec creprc_sync_tab[CREPRC_SYNC_SLOTS];
static uint32_t creprc_sync_gen;
static exec_lock_t creprc_sync_lock;
static exec_cv_t creprc_sync_cv;

void vms_creprc_sync_init(void)
{
    exec_lock_init(&creprc_sync_lock);
    exec_cv_init(&creprc_sync_cv);
}

void vms_creprc_sync_cleanup(void)
{
    exec_cv_destroy(&creprc_sync_cv);
    exec_lock_destroy(&creprc_sync_lock);
}

/* The live record `id` names, or NULL. Caller holds creprc_sync_lock. */
static struct creprc_sync_rec *creprc_sync_find(uint32_t id)
{
    uint32_t slot = id & 0xFFu;

    if (slot >= CREPRC_SYNC_SLOTS || id == 0)
        return NULL;
    if (creprc_sync_tab[slot].gen == 0 || creprc_sync_tab[slot].gen != (id >> 8))
        return NULL;
    return &creprc_sync_tab[slot];
}

/* OPEN: a fresh record for the calling creator. Records of creators that are
 * no longer running are reclaimed first (their creation can never finish). */
static uint32_t creprc_sync_open(uint32_t me, uint32_t *id_out)
{
    uint32_t owner[CREPRC_SYNC_SLOTS];
    uint32_t i, slot = CREPRC_SYNC_SLOTS;

    /* Snapshot the owners, test liveness unlocked (exec_pid_running may take
     * a sleeping substrate lock), then reclaim under the lock, re-checking the
     * slot still belongs to the same dead owner. */
    exec_lock(&creprc_sync_lock);
    for (i = 0; i < CREPRC_SYNC_SLOTS; i++)
        owner[i] = creprc_sync_tab[i].gen ? creprc_sync_tab[i].creator : 0;
    exec_unlock(&creprc_sync_lock);
    for (i = 0; i < CREPRC_SYNC_SLOTS; i++)
        if (owner[i] != 0 && owner[i] != me && exec_pid_running(owner[i]))
            owner[i] = 0;              /* alive: keep */
    exec_lock(&creprc_sync_lock);
    for (i = 0; i < CREPRC_SYNC_SLOTS; i++) {
        struct creprc_sync_rec *r = &creprc_sync_tab[i];
        if (owner[i] != 0 && owner[i] != me && r->gen && r->creator == owner[i])
            memset(r, 0, sizeof(*r));
        if (r->gen == 0 && slot == CREPRC_SYNC_SLOTS)
            slot = i;
    }
    if (slot == CREPRC_SYNC_SLOTS) {
        exec_unlock(&creprc_sync_lock);
        return SS__INSFMEM;
    }
    creprc_sync_gen = (creprc_sync_gen + 1u) & 0x00FFFFFFu;
    if (creprc_sync_gen == 0)
        creprc_sync_gen = 1;
    memset(&creprc_sync_tab[slot], 0, sizeof(creprc_sync_tab[slot]));
    creprc_sync_tab[slot].gen = creprc_sync_gen;
    creprc_sync_tab[slot].creator = me;
    *id_out = (creprc_sync_gen << 8) | slot;
    exec_cv_broadcast(&creprc_sync_cv);   /* a reclaimed slot's waiters: gone */
    exec_unlock(&creprc_sync_lock);
    return SS__NORMAL;
}

/*
 * creprc_sync_wait - wait on record `id` until `want` is in its state.
 *
 * `watch` is the substrate pid whose death also ends the wait (0: none); when
 * it is found not running, `on_death` is OR'd into the state (if nonzero) and
 * the wait ends with SS$_ABORT unless `want` was reached first. The creator's
 * death ends a task-side wait (`watch_creator`). Returns 0 with *st set, or
 * -EINTR (signal; nothing changed, the op may be re-issued).
 */
static long creprc_sync_wait(uint32_t id, uint32_t want, uint32_t watch,
                             uint32_t on_death, int watch_creator, uint32_t *st,
                             struct creprc_sync_rec *snap)
{
    for (;;) {
        struct creprc_sync_rec *r;
        uint32_t creator;
        int intr, to;

        exec_lock(&creprc_sync_lock);
        r = creprc_sync_find(id);
        if (r == NULL) {
            exec_unlock(&creprc_sync_lock);
            *st = SS__ABORT;            /* closed or reclaimed: the creation is over */
            return 0;
        }
        if ((r->state & want) == want) {
            *snap = *r;
            exec_unlock(&creprc_sync_lock);
            *st = SS__NORMAL;
            return 0;
        }
        if (r->state & CRS_ABANDONED) {
            *snap = *r;
            exec_unlock(&creprc_sync_lock);
            *st = SS__ABORT;
            return 0;
        }
        intr = exec_cv_wait_timeout(&creprc_sync_cv, &creprc_sync_lock,
                                    CREPRC_SYNC_POLL_MS, &to);
        r = creprc_sync_find(id);
        if (r != NULL && (r->state & want) == want) {
            *snap = *r;
            exec_unlock(&creprc_sync_lock);
            *st = SS__NORMAL;            /* the predicate wins over a signal */
            return 0;
        }
        creator = r ? r->creator : 0;
        exec_unlock(&creprc_sync_lock);
        if (intr)
            return -EINTR;
        if (watch != 0 && !exec_pid_running(watch)) {
            exec_lock(&creprc_sync_lock);
            r = creprc_sync_find(id);
            if (r != NULL && (r->state & want) != want) {
                if (on_death)
                    r->state |= on_death;
                exec_cv_broadcast(&creprc_sync_cv);
                exec_unlock(&creprc_sync_lock);
                *st = SS__ABORT;
                return 0;
            }
            exec_unlock(&creprc_sync_lock);
            continue;                     /* reached `want` just before dying */
        }
        if (watch_creator && creator != 0 && !exec_pid_running(creator)) {
            *st = SS__ABORT;
            return 0;
        }
    }
}

/*
 * vms_ioctl_creprc_sync - the $CREPRC creation record (above). `proc` is NULL
 * for ARRIVE and HOLD from a task that has no PCB yet; every creator-side op
 * needs the caller's PCB and the record to be the caller's.
 */
long vms_ioctl_creprc_sync(struct vms_proc *proc, unsigned long arg)
{
    struct vms_creprc_sync_args args;
    struct creprc_sync_rec *r, snap;
    uint32_t me = exec_current_pid();
    uint32_t st = SS__NORMAL;
    long rc;

    memset(&args, 0, sizeof(args));
    memset(&snap, 0, sizeof(snap));
    if (exec_copyin(&args, (const void *)arg, sizeof(args)))
        return -EFAULT;

    switch (args.op) {
    case VMS_CREPRC_SYNC_OPEN:
        if (proc == NULL)
            return -ESRCH;
        args.status = creprc_sync_open(me, &args.rec);
        goto out;

    case VMS_CREPRC_SYNC_ARRIVE:
        /* The task names itself: its pid is read here, never passed in. */
        exec_lock(&creprc_sync_lock);
        r = creprc_sync_find(args.rec);
        if (r == NULL) {
            exec_unlock(&creprc_sync_lock);
            args.status = SS__ABORT;
            goto out;
        }
        if ((r->state & CRS_ARRIVED) && r->task != me) {
            exec_unlock(&creprc_sync_lock);
            args.status = SS__BADPARAM;     /* another task already arrived */
            goto out;
        }
        r->task = me;
        r->state |= CRS_ARRIVED;
        exec_cv_broadcast(&creprc_sync_cv);
        exec_unlock(&creprc_sync_lock);
        rc = creprc_sync_wait(args.rec, CRS_ANSWERED, 0, 0, 1, &st, &snap);
        if (rc)
            return rc;
        args.status = st;
        args.value = (st & 1) ? snap.pcb_status : SS__ABORT;
        args.vms_pid = (st & 1) ? snap.vms_pid : 0;
        goto out;

    case VMS_CREPRC_SYNC_HOLD:
        rc = creprc_sync_wait(args.rec, CRS_ANSWERED, args.pid, CRS_ABANDONED, 1,
                              &st, &snap);
        if (rc)
            return rc;
        args.status = st;
        goto out;

    case VMS_CREPRC_SYNC_REPORT:
        exec_lock(&creprc_sync_lock);
        r = creprc_sync_find(args.rec);
        if (r == NULL || !(r->state & CRS_ARRIVED) || r->task != me) {
            exec_unlock(&creprc_sync_lock);
            args.status = r == NULL ? SS__ABORT : SS__NOPRIV;
            goto out;
        }
        r->report = args.value;
        r->state |= CRS_REPORTED;
        exec_cv_broadcast(&creprc_sync_cv);
        exec_unlock(&creprc_sync_lock);
        args.status = SS__NORMAL;
        goto out;

    case VMS_CREPRC_SYNC_ACCEPT:
    case VMS_CREPRC_SYNC_ANSWER:
    case VMS_CREPRC_SYNC_RESULT:
    case VMS_CREPRC_SYNC_CLOSE:
        break;
    default:
        args.status = SS__BADPARAM;
        goto out;
    }

    /* Creator-side ops: the caller is a VMS process and owns the record. */
    if (proc == NULL)
        return -ESRCH;
    exec_lock(&creprc_sync_lock);
    r = creprc_sync_find(args.rec);
    if (r == NULL || r->creator != me) {
        exec_unlock(&creprc_sync_lock);
        args.status = r == NULL ? SS__BADPARAM : SS__NOPRIV;
        goto out;
    }
    switch (args.op) {
    case VMS_CREPRC_SYNC_ANSWER:
        r->pcb_status = args.value;
        r->vms_pid = args.vms_pid;
        r->state |= CRS_ANSWERED;
        exec_cv_broadcast(&creprc_sync_cv);
        exec_unlock(&creprc_sync_lock);
        args.status = SS__NORMAL;
        goto out;
    case VMS_CREPRC_SYNC_CLOSE:
        memset(r, 0, sizeof(*r));
        exec_cv_broadcast(&creprc_sync_cv);
        exec_unlock(&creprc_sync_lock);
        args.status = SS__NORMAL;
        goto out;
    case VMS_CREPRC_SYNC_ACCEPT:
        exec_unlock(&creprc_sync_lock);
        rc = creprc_sync_wait(args.rec, CRS_ARRIVED, args.pid, CRS_ABANDONED, 0,
                              &st, &snap);
        if (rc)
            return rc;
        args.status = st;
        args.pid = (st & 1) ? snap.task : 0;
        goto out;
    default: /* VMS_CREPRC_SYNC_RESULT */ {
        uint32_t task = r->task;
        exec_unlock(&creprc_sync_lock);
        if (task == 0) {
            args.status = SS__BADPARAM;     /* RESULT only after an ACCEPT */
            goto out;
        }
        rc = creprc_sync_wait(args.rec, CRS_REPORTED, task, 0, 0, &st, &snap);
        if (rc)
            return rc;
        args.status = st;
        args.value = (st & 1) ? snap.report : 0;
        goto out;
    }
    }
out:
    if (exec_copyout((void *)arg, &args, sizeof(args)))
        return -EFAULT;
    return 0;
}

/*
 * vms_core_dispatch -- the ONE kernel-core dispatch table (rd vms-bbde,
 * title clause: "kernel-core dispatch table service-id -> handler shared by
 * Linux+NetBSD; per-substrate entry is a thin copy-in/dispatch/copy-out").
 * Every row calls the existing handler unchanged: signature
 * long vms_ioctl_X(struct vms_proc *, unsigned long), copyin INSIDE the
 * handler, ABI (vms_ioctl.h numbers) untouched. Substrate-only families
 * (Linux: the BG family, P0_MAP/P0_UNMAP/P1_MAP/VA; NetBSD: GETSYIMEM's substrate
 * memory query, the L2 family, LAN_SENSE device ioctls, CREPRC_SYNC/PING) stay
 * entry-side by design -- see docs/design-executive-process-lifecycle.md
 * sec 5.1. The dispatch-always CLUSTER_DIAG_* handlers receive the caller's
 * proc (they ignore it: (void)proc, vms_devtab.c) -- the ESTABLISH_SYSTEM
 * proc==NULL admission rule lives at the entries' resolvers (rd vms-5df4).
 * Row names are link-verified by the module build.
 */
extern long vms_ioctl_brkauth(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_diag_conn(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_diag_csb(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_diag_dlm(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_diag_join(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_diag_port(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_getsyi(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_member_get(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_setcluevt(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_start(struct vms_proc *, unsigned long);
extern long vms_ioctl_cluster_stop(struct vms_proc *, unsigned long);
extern long vms_ioctl_convert(struct vms_proc *, unsigned long);
extern long vms_ioctl_creprc_pcb(struct vms_proc *, unsigned long);
extern long vms_ioctl_ddir(struct vms_proc *, unsigned long);
extern long vms_ioctl_deq(struct vms_proc *, unsigned long);
extern long vms_ioctl_dfprot(struct vms_proc *, unsigned long);
extern long vms_ioctl_dlm_enum_standing(struct vms_proc *, unsigned long);
extern long vms_ioctl_dlm_enum_waits(struct vms_proc *, unsigned long);
extern long vms_ioctl_dlm_get_granted(struct vms_proc *, unsigned long);
extern long vms_ioctl_dlm_member_depart(struct vms_proc *, unsigned long);
extern long vms_ioctl_dlm_xnode(struct vms_proc *, unsigned long);
extern long vms_ioctl_enq(struct vms_proc *, unsigned long);
extern long vms_ioctl_establish_system(struct vms_proc *, unsigned long);
extern long vms_ioctl_get_resmaster(struct vms_proc *, unsigned long);
extern long vms_ioctl_getcli(struct vms_proc *, unsigned long);
extern long vms_ioctl_getexit(struct vms_proc *, unsigned long);
extern long vms_ioctl_getjpi(struct vms_proc *, unsigned long);
extern long vms_ioctl_getlki(struct vms_proc *, unsigned long);
extern long vms_ioctl_hiber(struct vms_proc *, unsigned long);
extern long vms_ioctl_lgi(struct vms_proc *, unsigned long);
extern long vms_ioctl_pprop(struct vms_proc *, unsigned long);
extern long vms_ioctl_pql_load(struct vms_proc *, unsigned long);
extern long vms_ioctl_pri(struct vms_proc *, unsigned long);
extern long vms_ioctl_procctl(struct vms_proc *, unsigned long);
extern long vms_ioctl_procscan(struct vms_proc *, unsigned long);
extern long vms_ioctl_rights(struct vms_proc *, unsigned long);
extern long vms_ioctl_setcli(struct vms_proc *, unsigned long);
extern long vms_ioctl_setexit(struct vms_proc *, unsigned long);
extern long vms_ioctl_setident(struct vms_proc *, unsigned long);
extern long vms_ioctl_setprn(struct vms_proc *, unsigned long);
extern long vms_ioctl_spawn_notify(struct vms_proc *, unsigned long);
extern long vms_ioctl_sysgen_load(struct vms_proc *, unsigned long);
extern long vms_ioctl_wake(struct vms_proc *, unsigned long);

long vms_core_dispatch(struct vms_proc *proc, unsigned long cmd,
			       unsigned long arg)
{
	switch (cmd) {
	case VMS_IOCTL_SETPRN:
		return vms_ioctl_setprn(proc, (unsigned long)arg);
	case VMS_IOCTL_GETJPI:
		return vms_ioctl_getjpi(proc, (unsigned long)arg);
	case VMS_IOCTL_PROCSCAN:
		return vms_ioctl_procscan(proc, (unsigned long)arg);
	case VMS_IOCTL_SETIDENT:
		return vms_ioctl_setident(proc, (unsigned long)arg);
	case VMS_IOCTL_ESTABLISH_SYSTEM:
		return vms_ioctl_establish_system(proc, (unsigned long)arg);
	case VMS_IOCTL_HIBER:
		return vms_ioctl_hiber(proc, (unsigned long)arg);
	case VMS_IOCTL_WAKE:
		return vms_ioctl_wake(proc, (unsigned long)arg);
	case VMS_IOCTL_SETEXIT:
		return vms_ioctl_setexit(proc, (unsigned long)arg);
	case VMS_IOCTL_GETEXIT:
		return vms_ioctl_getexit(proc, (unsigned long)arg);
	case VMS_IOCTL_SETCLI:
		return vms_ioctl_setcli(proc, (unsigned long)arg);
	case VMS_IOCTL_GETCLI:
		return vms_ioctl_getcli(proc, (unsigned long)arg);
	case VMS_IOCTL_DFPROT:
		return vms_ioctl_dfprot(proc, (unsigned long)arg);
	case VMS_IOCTL_DDIR:
		return vms_ioctl_ddir(proc, (unsigned long)arg);
	case VMS_IOCTL_PPROP:
		return vms_ioctl_pprop(proc, (unsigned long)arg);
	case VMS_IOCTL_LGI:
		return vms_ioctl_lgi(proc, (unsigned long)arg);
	case VMS_IOCTL_RIGHTS:
		return vms_ioctl_rights(proc, (unsigned long)arg);
	case VMS_IOCTL_PRI:
		return vms_ioctl_pri(proc, (unsigned long)arg);
	case VMS_IOCTL_BRKAUTH:
		return vms_ioctl_brkauth(proc, (unsigned long)arg);
	case VMS_IOCTL_PROCCTL:
		return vms_ioctl_procctl(proc, (unsigned long)arg);
	case VMS_IOCTL_CREPRC_PCB:
		return vms_ioctl_creprc_pcb(proc, (unsigned long)arg);
	case VMS_IOCTL_PQL_LOAD:
		return vms_ioctl_pql_load(proc, (unsigned long)arg);
	case VMS_IOCTL_SPAWN_NOTIFY:
		return vms_ioctl_spawn_notify(proc, (unsigned long)arg);
	case VMS_IOCTL_ENQ:
		return vms_ioctl_enq(proc, (unsigned long)arg);
	case VMS_IOCTL_DEQ:
		return vms_ioctl_deq(proc, (unsigned long)arg);
	case VMS_IOCTL_CONVERT:
		return vms_ioctl_convert(proc, (unsigned long)arg);
	case VMS_IOCTL_GETLKI:
		return vms_ioctl_getlki(proc, (unsigned long)arg);
	case VMS_IOCTL_GET_RESMASTER:
		return vms_ioctl_get_resmaster(proc, (unsigned long)arg);
	case VMS_IOCTL_DLM_MEMBER_DEPART:
		return vms_ioctl_dlm_member_depart(proc, (unsigned long)arg);
	case VMS_IOCTL_DLM_GET_GRANTED:
		return vms_ioctl_dlm_get_granted(proc, (unsigned long)arg);
	case VMS_IOCTL_DLM_ENUM_WAITS:
		return vms_ioctl_dlm_enum_waits(proc, (unsigned long)arg);
	case VMS_IOCTL_DLM_ENUM_STANDING:
		return vms_ioctl_dlm_enum_standing(proc, (unsigned long)arg);
	case VMS_IOCTL_DLM_XNODE:
		return vms_ioctl_dlm_xnode(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_MEMBER_GET:
		return vms_ioctl_cluster_member_get(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_SETCLUEVT:
		return vms_ioctl_cluster_setcluevt(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_GETSYI:
		return vms_ioctl_cluster_getsyi(proc, (unsigned long)arg);
	case VMS_IOCTL_SYSGEN_LOAD:
		return vms_ioctl_sysgen_load(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_START:
		return vms_ioctl_cluster_start(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_STOP:
		return vms_ioctl_cluster_stop(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_DIAG_PORT:
		return vms_ioctl_cluster_diag_port(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_DIAG_CONN:
		return vms_ioctl_cluster_diag_conn(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_DIAG_CSB:
		return vms_ioctl_cluster_diag_csb(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_DIAG_JOIN:
		return vms_ioctl_cluster_diag_join(proc, (unsigned long)arg);
	case VMS_IOCTL_CLUSTER_DIAG_DLM:
		return vms_ioctl_cluster_diag_dlm(proc, (unsigned long)arg);
	default:
		return -1;   /* entries resolve their own families first */
	}
}
