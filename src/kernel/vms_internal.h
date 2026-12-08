/* SPDX-License-Identifier: GPL-2.0 */
/*
 * vms_internal.h - Internal kernel module definitions for vms.ko
 *
 * Shared structures and prototypes between the kernel module subsystems.
 */

#ifndef _VMS_INTERNAL_H
#define _VMS_INTERNAL_H

#include <linux/types.h>
#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/wait.h>
#include <linux/rbtree.h>
#include <linux/mutex.h>
#include <linux/signal.h>
#include <linux/sched.h>
#include <linux/hashtable.h>
/*
 * ctype (isalnum/toupper) and the kstrtox number parsers (kstrtouint) are the
 * C-string vocabulary a shared-core facility relies on: a shared-core .c file
 * (under src/kernel-core) compiles against exec_* + this struct header ONLY and
 * may not include a
 * <linux/…> header of its own, so the Linux vms_internal.h -- the Linux
 * substrate's vocabulary header, the counterpart of the NetBSD twin's
 * <sys/systm.h> -- supplies them here. vms_mbx.c (rd vms-a88, Phase E) is the
 * first core facility to need them for its MBAn: device-name normalization;
 * vms_proctab.c (rd vms-846b, Phase F) adds the string.h spellings
 * (memcpy/memset/strncmp/strncpy) it uses on process names and user names.
 */
#include <linux/ctype.h>
#include <linux/kstrtox.h>
#include <linux/string.h>

#include "vms_ioctl.h"

/* ================================================================
 * VMS status codes (canonical definitions — do not redefine in .c files)
 * ================================================================ */

#define SS__NORMAL      0x00000001
#define SS__BADPARAM    0x00000014
/*
 * Process-table statuses -- ORACLE-PINNED (vms-8019).
 *
 * SOURCE: the reference lab OpenVMS VAX V7.3 node VAX1 (~/vax/cluster),
 * 2026-07-30, by two independent documented-tool observations:
 *
 *   1. LIBRARY/EXTRACT=$SSDEF/OUTPUT=SYS$SCRATCH:SSDEF.MAR
 *          SYS$LIBRARY:STARLET.MLB
 *      SEARCH SYS$SCRATCH:SSDEF.MAR "IVLOGNAM","DUPLNAM","NONEXPR"
 *        $EQU  SS$_DUPLNAM    148
 *        $EQU  SS$_IVLOGNAM   340
 *        $EQU  SS$_NONEXPR    2280
 *
 *   2. round-trip through the message formatter:
 *        F$MESSAGE(148)  -> %SYSTEM-F-DUPLNAM,  duplicate name
 *        F$MESSAGE(340)  -> %SYSTEM-F-IVLOGNAM, invalid logical name
 *        F$MESSAGE(2280) -> %SYSTEM-W-NONEXPR,  nonexistent process
 *
 * These replace 434 / 596 / 2540, which this tree carried and which the
 * same oracle disproves: F$MESSAGE(596) is %SYSTEM-F-VOLINV, and
 * SS$_VOLINV is 596 in $SSDEF.
 *
 * SS__IVLOGNAM is what the executive returns for a malformed
 * process-name string handed to VMS_IOCTL_SETPRN (unterminated buffer,
 * or zero length). The CHOICE of IVLOGNAM for a bad process name is
 * oracle-pinned too, behaviourally, on the same node:
 *   $ SET PROCESS/NAME="THISNAMEISWAYTOOLONG"
 *   %SET-E-NOTSET, error modifying process name
 *   -SYSTEM-F-IVLOGNAM, invalid logical name
 */
#define SS__DUPLNAM     148         /* duplicate process name (ssdef.h SS$_DUPLNAM) */
#define SS__NONEXPR     2280        /* nonexistent process (ssdef.h SS$_NONEXPR) */
#define SS__BADFILENAME 2072        /* SS$_BADFILENAME, docs/oracle/alpha84-starlet-defs/SSDEF.txt; the
                                     * XQP's answer to a 237-character ODS-5 name (rd vms-7e7e) */
#define SS__BADFILEVER  2080        /* SS$_BADFILEVER, same oracle: a second '.' in a new ODS-2
                                     * name (rd vms-b9c) */
#define SS__IVLOGNAM    340         /* invalid name string (ssdef.h SS$_IVLOGNAM) */
#define SS__NOPRIV      0x00000024
#define SS__NOOPER      10388       /* SS$_NOOPER (STARLET $SSDEF) */
#define SS__NOSYSLCK    10484       /* SS$_NOSYSLCK (STARLET $SSDEF) */
#define SS__ACCVIO      0x0000000C
/*
 * Event-flag and memory statuses -- ORACLE-PINNED (vms-68c, 2026-07-30),
 * full transcript in docs/oracle/vax73-event-flags.md. Same node and same
 * two-method protocol as the block above (OpenVMS VAX V7.3, VAX1):
 *
 *   LIBRARY/EXTRACT=$SSDEF ... SYS$LIBRARY:STARLET.MLB + SEARCH
 *     $EQU  SS$_WASCLR      1
 *     $EQU  SS$_WASSET      9
 *     $EQU  SS$_ILLEFC    236
 *     $EQU  SS$_INSFMEM   292
 *     $EQU  SS$_UNASEFC   564
 *   F$MESSAGE round-trip
 *     1   -> %SYSTEM-S-NORMAL,   normal successful completion
 *     236 -> %SYSTEM-F-ILLEFC,   illegal event flag cluster
 *     292 -> %SYSTEM-F-INSFMEM,  insufficient dynamic memory
 *     564 -> %SYSTEM-F-UNASEFC,  unassociated event flag cluster
 *
 * FOUR VALUES HERE WERE WRONG, and the same oracle names what each of them
 * actually is:
 *     WASCLR  was 5   -> F$MESSAGE(5)  = %NONAME-?-NOMSG (not a status at all)
 *     ILLEFC  was 44  -> F$MESSAGE(44) = %SYSTEM-F-ABORT
 *     UNASEFC was 48  -> F$MESSAGE(48) = %SYSTEM-W-BADATTRIB
 *     INSFMEM was 44  -> %SYSTEM-F-ABORT, under a comment asserting that 44
 *                        "matches real VMS". It does not.
 *
 * This was latent only because NOTHING in the product called the event flag
 * facility (vms-2a8): src/libvms/syssvc/sys_event.c kept all 128 flags in
 * per-process memory, so no event-flag status ever crossed /dev/vms. Wiring
 * it is what makes these values load-bearing, which is why they are pinned
 * in the same branch.
 *
 * SS__WASCLR == SS__NORMAL == 1 IS VMS, NOT A COLLISION. $SSDEF gives both
 * the value 1 and F$MESSAGE(1) has exactly one rendering. A caller
 * distinguishes "was clear" from "was set" by testing SS$_WASSET, never by
 * expecting a WASCLR value distinct from success. Do not "fix" this back.
 */
#define SS__INSFMEM     292         /* insufficient dynamic memory (ssdef.h SS$_INSFMEM) */
#define SS__EXASTLM     0x00002A04  /* AST quota exceeded */
#define SS__WASSET      9           /* flag/AST was enabled/set (ssdef.h SS$_WASSET) */
#define SS__WASCLR      1           /* flag/AST was disabled/clear (ssdef.h SS$_WASCLR) */
#define SS__ILLEFC      236         /* illegal event flag cluster (ssdef.h SS$_ILLEFC) */
#define SS__UNASEFC     564         /* unassociated common EFC (ssdef.h SS$_UNASEFC) */
/*
 * ============================================================
 * THE LOCK MANAGER YIELDS VMS CONDITION VALUES (vms-82a)
 * ============================================================
 * These six were a PRIVATE numbering -- 40/100/108/112/116/120 -- that no
 * VMS ever produced. The executive emitted them and kstat_to_ss(), running
 * in the CALLING PROCESS, mapped them onto the public ssdef.h constants.
 *
 * WHY THAT WAS A DEFECT AND NOT A SPELLING CHOICE. On real OpenVMS the
 * condition value IS what the lock manager yields; SS$_DEADLOCK is the
 * lock manager's answer, not a userspace rendering of it. Measured on the
 * old arrangement: mutating one case arm in sys_lock.c -- with ZERO
 * executive code changed -- moved what a public-API caller received from
 * 3594 to 2488, i.e. SS$_DEADLOCK became SS$_NOTQUEUED. That is a
 * DIFFERENT ANSWER, not a different spelling: a caller branching on the
 * status behaves differently. So part of the answer was decided outside
 * the executive, and the one facility cited as proof that OVMX does
 * executive residency properly (vms-ci.7, ENQ/DEQ -> kernel lock manager)
 * was the one still finishing its answer in userspace.
 *
 * NO NEW CONSTANT IS INVENTED HERE (Rule 8/Rule 10). Each value below is
 * the value src/libvms/include/ssdef.h ALREADY ships for that name, and
 * the pairing is the one kstat_to_ss() already asserted -- 100 <-> 
 * SS$_DEADLOCK, 108 <-> SS$_IVLOCKID, 116 <-> SS$_CVTUNGRANT and so on.
 * What changed is WHERE the value is produced, not WHAT it is. The
 * provenance of the numbers themselves is unchanged and is recorded above
 * the lock section of ssdef.h (single-lineage, not independently confirmed
 * against an official VSI $SSDEF extract); that remains open there and is
 * not settled, or worsened, by moving the value into the executive.
 *
 * SS__CANCELGRANT keeps its kernel name but carries SS$_CVTUNGRANT's
 * value: same concept (a queued conversion that could not be granted),
 * and that pairing is inherited from the mapping this replaces.
 * ============================================================
 */
#define SS__NOTQUEUED   2488        /* lock not queued (ssdef.h SS$_NOTQUEUED) */
#define SS__DEADLOCK    3594        /* deadlock detected (ssdef.h SS$_DEADLOCK) */
#define SS__IVLOCKID    8484        /* invalid lock ID (ssdef.h SS$_IVLOCKID) */
#define SS__SUBLOCKS    8492        /* sublocks still held (ssdef.h SS$_SUBLOCKS) */
#define SS__SYNCH       1673        /* granted synchronously (ssdef.h SS$_SYNCH) */
#define SS__CANCELGRANT 8508        /* conversion cancelled (ssdef.h SS$_CVTUNGRANT) */
#define SS__VALNOTVALID 2544        /* value block not valid (ssdef.h SS$_VALNOTVALID) */
/* An invalid buffer length (ssdef.h SS$_IVBUFLEN == 844, the value this tree
 * already ships for the name; NOT re-derived here, same discipline as the
 * block above). $ENQ's answer to a resource name of 0 or more than 31 bytes
 * -- observed, and the refusal src/libvms/syssvc/sys_lock.c makes on the
 * descriptor before the ioctl; the executive makes the same one on the count
 * it is handed (rd vms-326). */
#define SS__IVBUFLEN     844

/*
 * SS__UNSUPPORTED -- this tree's existing src/libvms/include/ssdef.h value
 * (SS$_UNSUPPORTED == 3658; also src/libvmssys/vms_errno.h), NOT independently
 * re-derived here, same discipline as the device-table block above so the
 * executive and the runtime cannot drift apart. The kernel DLM scaffolding
 * (vms-ci.5 DB) returns it for the paths that are honestly 0.4, not yet built:
 * an $ENQ whose resource DIRECTORY or MASTER resolves to a REMOTE node, which
 * would have to be forwarded over the VMS$VAXcluster VC (DC) or driven through
 * remastering (DD). It is the honest "not built yet" answer -- never a
 * fabricated remote grant (INV-6 spirit).
 */
#define SS__UNSUPPORTED 3658        /* unsupported operation (ssdef.h SS$_UNSUPPORTED) */

/*
 * Device-table statuses. Values are this tree's existing ssdef.h
 * (src/libvms/include/ssdef.h) -- they are NOT independently
 * re-derived here, so the executive and the runtime cannot drift
 * apart. Note that ssdef.h already carries an operator-sign-off flag
 * on SS$_NOSUCHDEV / SS$_NOMOREDEV (multi-source disagreement, see
 * vms-fb3); this file inherits that caveat rather than papering over
 * it. The CHOICE of status per condition is pinned to the oracle
 * where observable: SHOW DEVICE of an absent device on the ~/vax
 * OpenVMS VAX V7.3 lab reports
 *   %SYSTEM-W-NOSUCHDEV, no such device available
 * (docs/oracle/vax73-terminal-device.md).
 */
#define SS__IVCHAN      316         /* invalid I/O channel */
#define SS__IVDEVNAM    324         /* invalid device name */
#define SS__NOMOREDEV   2648        /* device scan exhausted */
#define SS__NOSUCHDEV   2312        /* no such device available */
#define SS__IVTIME      388         /* invalid time: ssdef.h SS$_IVTIME; $SETIME of a delta time (rd vms-642) */
#define SS__DEVMOUNT    108        /* device already mounted (ssdef.h SS$_DEVMOUNT) */
/*
 * SS__DEVNOTMOUNT (SS$_DEVNOTMOUNT == 124, this tree's src/libvms/include/
 * ssdef.h value, single-lineage the same way SS__NOSUCHDEV above is). The
 * Files-11 ODS-2 ACP $MOUNT (vms_ioctl_acp_mount, vms-127) returns it when the
 * named unit's backing block device is NOT a genuine ODS-2 volume -- the home
 * block / SCB fail the codec's validation (bad "DECFILE11B  " format, wrong
 * structure level, or a checksum mismatch). REJECT-THE-MEDIA is an OVMX design
 * choice of an already-grounded status (Rule 8): VMS's own MOUNT reports an
 * unrecognized structure through the MOUNT-facility message set (MOUNT-F-
 * FILESTRUCT, not an SS$ condition), which this tree does not carry, so the ACP
 * answers "this device could not be mounted" -- SS$_DEVNOTMOUNT -- rather than
 * inventing a status it cannot cite. Labelled as such in vmsfs_acp.c.
 */
#define SS__DEVNOTMOUNT 124        /* device not mounted / not a mountable volume */
/*
 * SS__DEVOFFLINE (SS$_DEVOFFLINE == 132, this tree's src/libvms/include/
 * ssdef.h value, single-lineage the same way SS__NOSUCHDEV above is; the
 * NetBSD twin carries the identical number for the identical reason).
 *
 * FC-P2.4: the cluster port and SCS answer with it when a CIRCUIT or a
 * CONNECTION exists but cannot carry the caller's traffic right now -- no VC
 * to that system, the peer's send window is spent, or the path was lost under
 * an open connection. It is an OVMX design choice of an ALREADY-GROUNDED
 * status (CLAUDE.md Rule 8), taken because OpenVMS's own SS$_PATHLOST /
 * SS$_INCONSTATE are not pinned to a value ANYWHERE in this tree and making
 * one up is precisely what that rule forbids -- the same call SS__ABORT's
 * comment below records for the BGn: driver's connection failures. When the
 * lab extracts $SSDEF the way the $SCSDEF oracle table was extracted, this
 * becomes a one-line correction in vms_pe.c / vms_scs.c's two mapping tables.
 */
#define SS__DEVOFFLINE  132        /* device offline (ssdef.h SS$_DEVOFFLINE) */
/*
 * SS__ABORT (SS$_ABORT == 44, this tree's src/libvms/include/ssdef.h value,
 * single-lineage the same way SS__EXQUOTA / SS__ENDOFFILE below are). The BGn:
 * driver (vms-527) returns it when a host-kernel socket operation
 * (connect/send/recv) fails -- the same status src/libvms/syssvc/sys_qio.c's
 * synchronous read/write path already maps a failed I/O to. Not the connection-
 * specific SS$_LINKDISCON/SS$_CONNECFAIL family (not oracle-pinned in this tree
 * yet); reusing an already-grounded status rather than inventing one this tree
 * cannot cite (CLAUDE.md Rule 8), the same choice vms_mbx.c makes for SS$_MBFULL.
 */
#define SS__ABORT       44          /* I/O aborted (ssdef.h SS$_ABORT) */
/*
 * The terminal class driver's read completions (rd vms-f8c). Values are the
 * oracle's: docs/oracle/vax73-starlet-defs/SSDEF.txt, "$EQU SS$_TIMEOUT 556"
 * (a timed read, IO$M_TIMED, that expired) and "$EQU SS$_HANGUP 716" (the
 * terminal's port went away under an outstanding read).
 */
#define SS__TIMEOUT     556
#define SS__HANGUP      716
/*
 * BGn: connect completions (rd vms-d0c4). A connect that the far side or the
 * network refuses completes with the condition VMS TCP/IP Services reports for
 * it, not a generic SS$_ABORT: connection refused (ECONNREFUSED) is
 * SS$_REJECT, no route to the network/host (ENETUNREACH / EHOSTUNREACH) is
 * SS$_UNREACHABLE, and a connect that timed out (ETIMEDOUT) is SS$_TIMEOUT
 * (above). Values are the oracle's: docs/oracle/vax73-starlet-defs/SSDEF.txt
 * "$EQU SS$_REJECT 660" and "$EQU SS$_UNREACHABLE 8340"; ssdef.h carries the
 * same values and the same citation.
 */
#define SS__REJECT      660
#define SS__UNREACHABLE 8340
/*
 * Allocation statuses. Unlike the four above, these two were measured
 * directly on the oracle rather than inherited: VMS's own message
 * facility on the ~/vax OpenVMS VAX V7.3 lab reports
 *   2112 %SYSTEM-W-DEVALLOC, device already allocated to another user
 *   2136 %SYSTEM-W-DEVNOTALLOC, device not allocated
 * and $ALLOC/$DALLOC were observed returning exactly those conditions
 * (docs/oracle/vax73-terminal-device.md sections 7-9). ssdef.h carries
 * the same values and the same citation.
 */
#define SS__DEVALLOC    2112        /* device already allocated to another user */
#define SS__DEVNOTALLOC 2136        /* device not allocated */
/*
 * Files-11 ACP file-open statuses (vms-204, epic vms-208). Single-lineage from
 * this tree's src/libvms/include/ssdef.h -- SS$_NOSUCHFILE == 2320 ("no such
 * file", the fail-honest answer when an IO$_ACCESS name/FID resolves to no
 * directory entry / header) and SS$_FILNOTACC == 172 ("file not accessed", an
 * IO$_DEACCESS of a channel with no file accessed on it). Not re-derived; the
 * same values ssdef.h carries. (SS$_NOPRIV for a protection-denied open is
 * SS__NOPRIV, already defined above.)
 */
#define SS__NOSUCHFILE  2320        /* no such file (IO$_ACCESS resolve miss) */
#define SS__ACCONFLICT  2048        /* file access conflict (INSTALL ADD of a file open for write) */
#define SS__FILNOTACC   172        /* file not accessed (IO$_DEACCESS w/o access) */
/*
 * SS__DEVICEFULL (SS$_DEVICEFULL == 2664): a PUBLIC STARLET SYSTEM-facility code
 * ("%SYSTEM-?-DEVICEFULL, device full"), added for the ACP IO$_WRITEVBLK
 * implicit-extend path (vms-c60) as the HONEST answer when a write past EOF
 * cannot allocate the shortfall from BITMAP.SYS -- never a fabricated success
 * (INV-6). Rule 8: a documented status-code number, not a lab-observed value.
 * The write-locked case (channel accessed read-only) returns the already-defined
 * SS__NOPRIV rather than a newly-introduced SS$_WRITLCK, to avoid an un-grounded
 * constant on an asserted path (the oracle-authentic SS$_WRITLCK is a labelled
 * follow-up, the same footing #633 used for its SS__DEVALLOC "busy" choice).
 */
#define SS__DEVICEFULL  2128        /* device full (extend cannot allocate) */
/* Access control list statuses (vms-d404), values from the STARLET oracle
 * (docs/oracle/alpha84-starlet-defs/SSDEF.txt). */
#define SS__ACLEMPTY    2512        /* access control list is empty */
#define SS__NOENTRY     2520        /* no such ACE */
#define SS__ACLFULL     2552        /* no room in the ACL */
#define SS__IVACL       8676        /* invalid access control list entry */
/*
 * SS__NOMOREFILES (SS$_NOMOREFILES == 2352, %X0930) -- ORACLE-PINNED (vms-a0b,
 * 2026-08-17). MEASURED on the reference lab OpenVMS VAX V7.3 node VAX1 by
 * assembling `.LONG SS$_NOMOREFILES` after `$SSDEF` and reading the resolved
 * absolute value off the MACRO/LIST listing (00000930 == 2352); cross-checked
 * against SS$_NOMOREDEV = 00000A58 = 2648 in the same run (matches this tree's
 * SS__NOMOREDEV exactly, confirming the method). src/libvms/include/ssdef.h
 * carries the same value + the full provenance. The Files-11 ODS-2 ACP's
 * IO$_ACPCONTROL wildcard directory search ($SEARCH) returns it when the
 * wildcard context is exhausted (VSI I/O User's Reference, "ACP-QIO Interface").
 */
#define SS__NOMOREFILES 2352        /* no more files (wildcard $SEARCH exhausted) */
/*
 * SS__EXQUOTA -- this tree's existing src/libvms/include/ssdef.h value
 * (SS$_EXQUOTA == 28), NOT independently re-derived here, same discipline
 * as the device-table block above. ssdef.h carries no oracle citation for
 * it (a pre-existing, single-lineage value); mailboxes (vms-d44) reuse it
 * for "no room for this message" -- both a per-message size over maxmsg
 * and the aggregate bufquo being full -- rather than inventing a new
 * status this tree cannot oracle-pin (real VMS's SS$_MBFULL is not yet
 * measured against any reference lab; see src/kernel/vms_mbx.c).
 */
#define SS__EXQUOTA     28
/* SS__VASFULL / SS__PAGOWNVIO -- $EXPREG/$CRETVA (rd vms-bc53). Oracle-pinned:
 * docs/oracle/alpha84-starlet-defs/SSDEF.txt (SS$_VASFULL 580, SS$_PAGOWNVIO 492). */
#define SS__VASFULL     580
#define SS__PAGOWNVIO   492
/* SS__MBTOOSML -- SS$_MBTOOSML (412): a mailbox message bigger than the
 * mailbox's maximum message size. Oracle-pinned: the V7.3 STARLET dump
 * (docs/oracle/vax73-starlet-defs/SSDEF.txt) and the semantic oracle, which
 * observed a 41-byte write to a 40-byte-maxmsg mailbox return it on real VAX
 * V7.3 and Alpha V8.4 (docs/oracle/semantics/io/, IO.MBX.WRITE.TOOBIG). */
#define SS__MBTOOSML    412
/* SS__MBFULL -- SS$_MBFULL (2264): a mailbox write that asked not to wait
 * (IO$M_NORSWAIT) found no room for its message (rd vms-c6d1). Value from the
 * V7.3 and V8.4 STARLET dumps (docs/oracle/{vax73,alpha84}-starlet-defs/SSDEF.txt). */
#define SS__MBFULL      2264

/*
 * SS__ENDOFFILE -- this tree's existing src/libvms/include/ssdef.h value
 * (SS$_ENDOFFILE == 2160), same single-lineage discipline as SS__EXQUOTA
 * above (not independently oracle-pinned here). The mailbox read path
 * returns it for a $QIO IO$M_NOW read that finds the mailbox empty: the
 * public VSI OpenVMS I/O User's Reference Manual (Mailbox Driver) documents
 * that a read specifying IO$M_NOW completes immediately, and an empty
 * mailbox completes such a read with an end-of-file status (vms-5df).
 */
#define SS__ENDOFFILE   2160

/*
 * SS__NOTALLPRIV -- ORACLE-PINNED (vms-2b8).
 *
 * MEASURED on the reference lab OpenVMS VAX V7.3 node VAX1, 2026-07-30,
 * by the implementer of vms-2b8 (docs/oracle/vax73-privileges.md §1):
 *   $ WRITE SYS$OUTPUT "1664="+F$MESSAGE(1664)
 *   1664=%SYSTEM-W-NOTALLPRIV, not all requested privileges authorized
 * (vms-f811: the lab's own $SSDEF gives the SYMBOL the value 1665, severity S;
 * F$MESSAGE prints the message for 1664 too because it keys on the id and takes
 * the severity letter from the code's low bits. The value below is 1665.)
 *
 * This tree's src/libvms/include/ssdef.h carried 532, which the SAME
 * oracle disproves in the same session:
 *   $ WRITE SYS$OUTPUT "532="+F$MESSAGE(532)
 *   532=%SYSTEM-F-RESULTOVF, resultant string overflow
 * ssdef.h is corrected under this item to agree.
 *
 * SS__NOPRIV (36) was verified in the same session and already agreed:
 *   36=%SYSTEM-F-NOPRIV, insufficient privilege or object protection violation
 */
#define SS__NOTALLPRIV  1665   /* the V7.3 $SSDEF value (vms-f811; severity SUCCESS, a partial-success condition) */

/*
 * Logical-name statuses (vms-d37). Values are this tree's existing
 * src/libvms/include/ssdef.h, NOT independently re-derived here, so the
 * executive and the runtime cannot drift apart -- same discipline as the
 * device-table block above.
 *
 *   SS$_SUPERSEDE 1585  -- an existing name was replaced (ssdef.h, oracle
 *                         provenance recorded there)
 *   SS$_NOLOGNAM  444  -- no logical name match (ssdef.h, ORACLE-PINNED
 *                         vms-8019)
 *
 * SS__EXLNMQUOTA IS THE ONE VALUE NOT YET IN ssdef.h. It is ORACLE-PINNED,
 * not self-certified: docs/design-logical-name-placement.md §4.2 records the
 * vms-ln0 round-3 veracity adversary running F$MESSAGE(8780) on the reference
 * lab OpenVMS VAX V7.3 (lab-1, node vax1) and getting %SYSTEM-...-EXLNMQUOTA.
 * The coupled ssdef.h edit is tracked in vms-556. It is the status the
 * executive returns when the fixed arena is full -- VMS's "exceeded logical
 * name quota" condition, not "insufficient memory".
 */
#define SS__SUPERSEDE   1585
#define SS__NOLOGNAM    444
#define SS__NOLOGTAB    8852        /* SS$_NOLOGTAB (src/libvms/include/ssdef.h) */
#define SS__EXLNMQUOTA  8780        /* oracle-pinned lab-1 F$MESSAGE (design §4.2, vms-556) */

/*
 * Default privilege set for processes with no elevated credential.
 *
 * These are the two privileges OpenVMS grants essentially every user, so
 * they are what a process gets when the executive can prove nothing more
 * about it. The BIT POSITIONS are oracle-pinned (TMPMBX 15, NETMBX 20 --
 * docs/oracle/vax73-privileges.md §2), which is the correction: this
 * constant previously read (1<<7)|(1<<8) with the comment
 * "TMPMBX | NETMBX", and bits 7 and 8 are LOG_IO and GROUP. The
 * executive was handing out two privileges while naming two others.
 */
#define VMS_DEFAULT_PRIVS   (VMS_PRV_M_TMPMBX | VMS_PRV_M_NETMBX)

/*
 * The SYSTEM process's CONSTRUCTED identity (vms-a17e).
 *
 * On OpenVMS, EXEC_INIT constructs the system process's identity; LOGINOUT
 * is SYSUAF's FIRST reader. Until this item OVMX inverted that: a userspace
 * process (src/ovmx_provision/ovmx_provision.c) read SYSUAF's SYSTEM record
 * and asked the executive to stamp it via VMS_IOCTL_SETIDENT, which is the
 * exact shape reserved for LOGINOUT authenticating an arbitrary user. The
 * fix follows the OPA0: precedent in vms_devtab.c: the executive creates
 * the fact itself, from constants it owns, rather than trusting a
 * caller-supplied value that happens to have come from a file read.
 * vms_ioctl_establish_system() (vms_proctab.c) is the ioctl that hands a
 * process this identity -- note it takes NO username/uic/privs arguments,
 * unlike VMS_IOCTL_SETIDENT: there is nothing for a caller to supply.
 *
 * UIC [1,4] -- ORACLE-PINNED, not invented here. AUTHORIZE's own SYSUAF.DAT
 * is owned by UIC [1,4] (docs/oracle/vax73-authorize-privilege.md: "owner
 * UIC [1,4]", from the reference lab's OpenVMS VAX V7.3 AUTHORIZE probe).
 * src/libvms/syssvc/sys_security.c's uic_is_system() cites the identical
 * fact ("the SYSTEM account's real UIC [1,4]"), and
 * tools/vmsfs_master.c's MASTER_UIC_GROUP/MASTER_UIC_MEMBER encode the same
 * pair for the same account. Three independent sites, one number.
 *
 * Privileges ALL -- OpenVMS ships its default SYSTEM account with every
 * privilege (OpenVMS System Manager's Manual, default UAF template); OVMX's
 * own distro/rootfs/.../SYSUAF.DAT SYSTEM record carries PRIVILEGES=ALL,
 * which is the fact this constant constructs rather than a file OVMX reads
 * at boot to learn it. VMS_PRV_M_SYSTEM_ALL mirrors userspace's PRV$M_ALL
 * (src/libvms/include/prvdef.h) -- both are simply "every bit", so unlike
 * VMS_PRV_M_ENFORCED this needs no _Static_assert bit-position agreement
 * with that header.
 */
#define VMS_SYSTEM_UIC          ((1u << 16) | 4u)   /* [1,4] */
#define VMS_PRV_M_SYSTEM_ALL    (~(uint64_t)0)

/* ================================================================
 * Per-process VMS state
 *
 * Allocated on VMS_IOCTL_REGISTER, looked up by Linux pid.
 * Freed when the process exits (via task_work or explicit cleanup).
 * ================================================================ */

/* Maximum AST queue depth per access mode */
#define VMS_AST_MAX_PER_MODE    64

/* Maximum locks per process */
#define VMS_MAX_LOCKS_PER_PROC  256

struct vms_ast_entry {
    struct list_head    list;
    uint64_t            astadr;     /* userspace handler address */
    uint64_t            astprm;     /* parameter to handler */
    uint8_t             acmode;     /* access mode (0-3) */
};

struct vms_ast_state {
    struct list_head    pending;    /* list of vms_ast_entry */
    int                 count;      /* number of pending ASTs */
    int                 enabled;    /* delivery enabled for this mode */
    spinlock_t          lock;
};

/* Common event flag cluster (shared between processes) */
struct vms_common_ef_cluster {
    struct list_head    list;
    char                name[32];
    uint32_t            flags;      /* 32-bit event flag state */
    uint32_t            prot;       /* protection mask */
    uint32_t            perm;       /* permanent flag */
    int                 refcount;
    wait_queue_head_t   waitq;
    spinlock_t          lock;
};

/* Per-process event flag state */
struct vms_ef_state {
    uint32_t            local[2];       /* clusters 0 (EFN 0-31) and 1 (EFN 32-63) */
    struct vms_common_ef_cluster *common[2]; /* clusters 2 (EFN 64-95) and 3 (EFN 96-127) */
    wait_queue_head_t   waitq;          /* wait queue for local flags */
    spinlock_t          lock;
};

/* Lock entry (per-process view of a granted/waiting lock) */
struct vms_lock_entry {
    struct list_head    proc_list;      /* link in process's lock list */
    struct list_head    res_granted;    /* link in resource's granted list */
    struct list_head    res_waiting;    /* link in resource's waiting list */
    struct list_head    res_proxy;      /* link in resource's PROXY list (FC-P4.4).
                                         * A proxy LKB is on exactly this one and
                                         * never on granted/waiting, so the LOCAL
                                         * granting algorithm structurally cannot
                                         * see -- let alone grant -- a lock the
                                         * cluster masters elsewhere (INV-6). */
    struct rb_node      rb_node;        /* in global lock ID tree */
    uint32_t            lkid;
    uint32_t            granted_mode;   /* current granted mode (0-5) */
    uint32_t            requested_mode; /* requested mode if waiting */
    uint32_t            flags;          /* LCK_M_* */
    uint64_t            astadr;         /* completion AST */
    uint64_t            astprm;
    uint64_t            blkastadr;      /* blocking AST */
    uint64_t            blkastprm;      /* blocking-AST parameter (FC-P4.4). The
                                         * cross-node BLKAST the master sends
                                         * carries the parameter the holder
                                         * registered with its own request; the
                                         * LKB remembers it so the delivered AST
                                         * is the holder's, not a default. 0 =>
                                         * VMS's own fallback, the lock id. */
    uint8_t             valblk[LCK_VALBLK_SIZE];
    /*
     * ON A PROXY: the SEQUENCE of the block the MASTER last delivered to this
     * lock -- read off its grant (body[52:56], beside the block at
     * body[36:52]; vms_lock_dlm_proxy_grant_recv), never a number this node
     * invented (rd vms-8159). It is what lets a survivor's op-0x08 failover
     * record carry `valblk` at body[88:104] with it at body[104:108], as a
     * real survivor does (RA1b VAX3: RMLVB-0123456789, 1). 0 = this node holds
     * no master-delivered block for the lock: never granted one, or its own
     * value-block WRITE replaced it (the sequence a write advances to is rd
     * vms-85c1's, not invented here). Unused on a local lock. Mirror in
     * src/kernel-netbsd/vms_internal.h.
     */
    uint32_t            valblk_seq;
    struct vms_lock_resource *resource;
    struct vms_proc     *proc;
    int                 waiting;        /* 1 if on waiting list */
    uint8_t             quorum_stall;   /* THE QUORUM HANG (FC-P8.1, rd vms-b6d,
                                         * src/kernel-core/vms_dlm_quorum.h). 1 =
                                         * this request is on the waiting queue
                                         * because the CLUSTER has lost quorum,
                                         * NOT because a holder blocks it. It is
                                         * therefore not an edge in any wait-for
                                         * graph (check_deadlock skips it) and no
                                         * $DEQ may grant it -- only
                                         * vms_lock_quorum_resume() clears it, on
                                         * the connection manager's regain edge.
                                         * Mirrored in src/kernel-netbsd/
                                         * vms_internal.h and tests/cluster/host/
                                         * lock_host_internal.h. */
    int                 refcount;       /* reference count for safe lookup */
    wait_queue_head_t   wait_wq;        /* sync ENQ ($ENQW): blocker sleeps here */
    int                 grant_state;    /* sync wake: 0=pending, SS__NORMAL=granted,
                                         *            SS__DEADLOCK=cycle detected */
    uint8_t             acmode;         /* access mode $ENQ was issued from
                                         * (0-3). NOT a lock mode (see
                                         * granted_mode above). Image rundown
                                         * (vms-68f.v) dequeues locks owned at
                                         * USER mode; inner-mode locks are
                                         * process-permanent. See
                                         * vms_proc_rundown_locks(). */
    uint32_t            req_csid;       /* cluster CSID this lock is held FOR.
                                         * 0 = a local process on THIS node owns
                                         * it (the common case). Non-zero = a
                                         * cross-node grant: the master holds this
                                         * lock on behalf of a REMOTE node whose
                                         * CSID this is (DLM epic vms-7fa rung 2,
                                         * vms-e8f1). Set from vms_enq_args
                                         * .owner_csid at creation; surfaced by
                                         * GET_RESMASTER.remote_holder_csid. */
    uint32_t            req_lkid;       /* the REMOTE requester's own lock handle
                                         * for a cross-node grant (vms-6ca, DLM
                                         * epic vms-7fa rung H5). 0 for a local
                                         * lock. Set from the wire ENQ's req_lkid
                                         * so a later deferred GRANT (sent when
                                         * this lock's release grants a queued
                                         * cross-node waiter) can name the
                                         * requester's ORIGINAL request. */
    uint32_t            parent_id;      /* the lkid of this lock's PARENT lock, or
                                         * 0 for a root (parentless) lock. Set from
                                         * vms_enq_args.parid at creation; reported
                                         * by GETLKI. RMS record locks (vms-0dd)
                                         * carry the file-access lock (vms-50e) as
                                         * parent, so a record lock is getlki-
                                         * visible UNDER its file lock. Every
                                         * existing $ENQ passes parid=0 (a root
                                         * lock), so this is purely additive. The
                                         * parent-child AUTO-RELEASE cascade is a
                                         * follow-on (vms-489), not wired here. */
    /*
     * THE PARENT'S MASTER HANDLE (rd vms-b67a), for a sub-lock whose parent is
     * a lock the CLUSTER holds. The request that carries this lock to its
     * master names its parent by the PAIR (our handle for the parent, the
     * master's handle for the parent) at body[36:44] -- grounded on 7 real
     * VAX-to-VAX sub-lock requests, where the pair is byte-for-byte the pair
     * that parent's own grant carried. `parent_id` above is the first half;
     * this is the second, READ OFF THE PARENT LKB by vms_enq_core_ex while it
     * still holds a reference on it, because the only other way to reach it at
     * post time would be to take the PARENT resource's lock while holding the
     * CHILD's.
     *
     * 0 for a root lock and for a sub-lock under a LOCAL parent (which this
     * node masters, so no request leaves). A sub-lock under a proxy parent
     * whose grant has not arrived cannot be composed at all -- a zero here is
     * what a ROOT record means on the wire, and a master that received one
     * would create a SECOND root for the name -- so vms_enq_core_ex refuses
     * that $ENQ rather than letting this field be 0 on a frame.
     */
    uint32_t            parent_master_lkid;
    /*
     * ON A WAITING PROXY: the handle the master named when it QUEUED this
     * request -- body[20:24] of its 0xfb answer (rd vms-1b68). Non-zero is the
     * proof the master really holds the request in a queue, which is what lets
     * a survivor re-send it to the tree's new master if that master leaves.
     * 0 = never acknowledged (or granted since). Never put on a frame by the
     * requester paths; `master_lkid` stays UNSET until a grant. Mirror in
     * src/kernel-netbsd/vms_internal.h and tests/cluster/host/
     * lock_host_internal.h.
     */
    uint32_t            queued_master_lkid;
    /*
     * PROXY LKB (FC-P4.4, design SS3.4 + hard call 7; Davis p. 6-52's *process
     * copy*). proxy == 1 marks the requester-side image of a lock this node
     * does NOT master: the executive holds a real lock block for it -- so
     * $GETLKI, $DEQ, convert, blocking-AST delivery and the value block all
     * have ONE object to operate on -- but only a message from the MASTER can
     * ever change its granted mode. It is linked on res_proxy (above), never on
     * the resource's granted/waiting queues, so try_grant_waiters() and
     * lock_compatible() cannot reach it: the executive is structurally unable
     * to auto-grant a lock the cluster owns. This replaces the vms_dlm_origin
     * side list, which duplicated these fields on a second keyspace.
     *
     * master_csid: the node that masters the resource. master_lkid: THAT node's
     * own handle for this lock, 0 until a message from the master named it --
     * an unset handle is never emitted (the VMS_DLM_LKID_UNSET refusal; a
     * placeholder lock id bugchecked a real VAX with INVLOCKID).
     * blkast_count: genuine cross-node blocking-AST deliveries, 0 until the
     * first one fires (a real counter, never a plausible default).
     */
    uint8_t             proxy;
    uint32_t            master_csid;
    uint32_t            master_lkid;
    uint32_t            blkast_count;
    /*
     * THE REMASTER ADOPTION THAT INSTALLED THIS LOCK (rd vms-14fd,
     * src/kernel-core/vms_dlm_adopt.h). Non-zero only on a master-side LKB this
     * node created while ADOPTING a lock tree a departing/relieved master handed
     * over, and then it is that adoption's generation number. 0 on every other
     * lock, including every lock made by $ENQ or by the cross-node serve.
     *
     * It exists so an adoption can be UNDONE EXACTLY. A record refused halfway
     * through a tree leaves locks a holder still believes it holds, and the only
     * safe answer is to release precisely the ones this adoption installed --
     * not "every lock of that CSID" (which would take the holder's unrelated
     * locks) and not "every lock on the tree" (which would take another
     * holder's). Cleared the moment the adoption completes, so a completed
     * tree's locks are ordinary master-side locks with no transaction behind
     * them. Mirrored in src/kernel-netbsd/vms_internal.h and
     * tests/cluster/host/lock_host_internal.h.
     */
    uint32_t            adopt_gen;
};

/* Lock resource (named resource in the lock database) */
struct vms_lock_resource {
    struct hlist_node   hash_node;      /* in global resource hash */
    char                name[32];
    /*
     * HOW MANY OF THOSE BYTES ARE THE NAME (rd vms-326).
     *
     * A VMS RESOURCE NAME IS COUNTED, NOT TERMINATED, and may contain NULs:
     * RMS names a file-access lock 'RMS$' + the 6-byte file id + 0x02 + the
     * 12-byte space-padded volume label + three NULs (26 bytes, measured on
     * 1,130 real cat-0x02 frames -- tools/cluster/dlm_rms_name_hash_check.py).
     * Measuring this block's name with strnlen instead would make every
     * same-file-id name on every volume ONE resource, which is what refused a
     * reader of one file on behalf of a writer of another (rd vms-acf3), and
     * would put a 7-byte truncation at body[47:55] on the wire.
     *
     * 1..31, set at creation from the counted name the caller stated and never
     * changed; it is part of the identity every lookup matches on (`struct
     * res_key`). The byte after the name is kept NUL so a diagnostic printf of
     * an ASCII name is still safe. Mirror in src/kernel-netbsd/vms_internal.h
     * and tests/cluster/host/lock_host_internal.h.
     */
    uint8_t             name_len;
    /*
     * THE REST OF THE RESOURCE'S IDENTITY (rd vms-b5b0). A VMS resource name is
     * QUALIFIED: two $ENQs name the same resource only if they agree on the
     * name, the parent, the ACCESS MODE, and the UIC GROUP -- and the group is
     * 0 for a name enqueued with LCK$M_SYSTEM (system services reference,
     * $ENQ). The same two values are the resource's identity ON THE WIRE
     * (body[44:46] group, body[46] mode; vms_cluster_codec_dlm.h), which is why
     * they must live here and not only on the LKB: the directory hash is a
     * function of them (src/kernel-core/vms_dlm_hash.h), so a resource block
     * that did not know its own group and mode could not be routed without
     * inventing one. Set at creation from a real executive read (the enqueuing
     * process's UIC and mode, or the parsed identity of an inbound frame) and
     * never changed; matched on every lookup. Mirror in
     * src/kernel-netbsd/vms_internal.h.
     */
    uint16_t            res_group;
    uint8_t             res_mode;
    struct list_head    granted;        /* granted lock list */
    struct list_head    waiting;        /* waiting lock list (FIFO) */
    struct list_head    proxies;        /* PROXY LKBs for this resource when it
                                         * is mastered on ANOTHER node (FC-P4.4).
                                         * Deliberately a THIRD queue: the local
                                         * granting algorithm walks granted and
                                         * waiting only, so it can never grant a
                                         * lock the cluster masters elsewhere. */
    uint8_t             valblk[LCK_VALBLK_SIZE]; /* resource value block */
    /*
     * THE VALUE BLOCK'S SEQUENCE (rd vms-ed5). A real V7.3 node carries one
     * beside every resource value block and puts it on the wire: a lock-tree
     * remaster's op-0x12 record carries the holder's block at body[88:104] and
     * this number at body[104:108], and the new master's 82/01 answer returns
     * both -- 420 of 420 real pairs (vms_cluster_codec_dlm.h rule 2). Without
     * it an adopted resource could only answer a sequence of 0 where the
     * holder said 0x15a, which tells the holder its block was reset.
     *
     * TODAY ONLY AN ADOPTION SETS IT (vms_lock.c dlm_adopt_link_lkb), read
     * off the record that handed the resource over. That a value-block WRITE
     * must also advance it is real VMS behaviour this executive does not have
     * yet; it is rd vms-85c1, and until then this field is only ever what a
     * remaster was told, never a number this node invented. Mirror in
     * src/kernel-netbsd/vms_internal.h.
     */
    uint32_t            valblk_seq;
    spinlock_t          lock;
    int                 refcount;
    struct vms_lock_resource *parent;

    /*
     * DLM directory + mastering. On OpenVMS every resource TREE is MASTERED on
     * one node, found by routing a lookup to the tree's DIRECTORY node -- the
     * entry of the Lock Directory Weight Vector at `(dir_hash >> 16) mod n` (Davis
     * pp. 6-31/6-32). All five fields below are read and written under `lock`
     * above; the full contract is in src/kernel-core/vms_dlm_ldwv.h and the
     * mirror of these fields is in src/kernel-netbsd/vms_internal.h.
     */

    /*
     * THE DIRECTORY (FC-P4.3, src/kernel-core/vms_dlm_ldwv.h).
     *
     * dir_hash is the resource's directory hash value (32 bits, cat-0x02 op-0x01
     * body[128:132], rd vms-4fb) AS THE CLUSTER
     * PUTS IT ON THE WIRE (Davis p. 6-50). It is LEARNED -- by
     * vms_lock_dlm_learn_dir_hash() from a parsed cat-0x02 frame -- and
     * never computed: the hash function is not published at the bit level,
     * and a wrong value makes the directory node install the sender as
     * master of somebody else's resource. hash_known 0 means "no lookup may
     * be sent for this name", not "hash 0".
     *
     * dir_csid is the directory node the weight vector named for that hash;
     * 0 there means THIS node (p. 6-32). It is meaningful only while
     * dir_valid is set AND dir_gen still equals the vector's generation --
     * which is how a cached resolution is discarded the moment the vector
     * changes at a state transition (p. 6-33).
     *
     * master_csid is the node that masters the resource; 0 = unmastered.
     */
    uint32_t            dir_hash;
    uint8_t             hash_known;
    /* WHERE dir_hash CAME FROM (rd vms-b5b0): 0 = a value some system in this
     * cluster put on the wire for this exact identity; 1 = a value this node
     * computed with vms_dlm_name_hash_proven() for an identity no frame has
     * named yet. Both are held values and both may ride a frame; a learned one
     * REPLACES a computed one (and the disagreement is counted), and only a
     * learned one keeps a resource block alive past its last lock. */
    uint8_t             hash_computed;
    uint8_t             dir_valid;
    uint32_t            dir_gen;
    uint32_t            dir_csid;       /* directory node CSID; 0 = this node */
    uint32_t            master_csid;    /* mastering node CSID; 0 = unmastered */    /* rd vms-c55: the directory node that was TOLD this node masters this
     * resource (its lookup answer was "you master it"); 0 = no directory
     * holds an entry for it. A removal is sent only to that node. */
    uint32_t            dir_told_csid;
};

/* Per-process VMS state */
/* One ended subprocess's termination record (rd vms-9f32), kept in its
 * creator's PCB until the creator collects it. */
#define VMS_TERMREC_MAX 16
/* What a deleted process's creator is told (rd vms-9f32), captured at the claim. */
struct vms_termination {
    uint32_t owner_vms_pid, vms_pid, linux_pid, condition;
    uint8_t  has_status, compl_armed, compl_acmode, handed_on;
    uint32_t compl_parent_pid, compl_efn;
    uint64_t compl_astadr, compl_astprm;
    uint32_t owner_linux_pid, compl_parent_linux_pid; /* the creating / arming TASK (rd vms-e70f) */
    uint32_t term_mbx_unit;     /* the termination mailbox (rd vms-6d9), 0 = none */
};

struct vms_termrec {
    uint32_t vms_pid;           /* 0 = empty slot */
    uint32_t linux_pid;
    uint32_t condition;         /* the recorded $STATUS, or SS$_ABORT */
    uint8_t  has_status;        /* 1 iff the process recorded one itself */
    uint8_t  pad[3];
};

struct vms_proc {
    struct hlist_node   hash_node;      /* in global process hash */
    pid_t               linux_pid;      /* Linux thread-group id == getpid(2)
                                         * (key). NOT a thread id: one PCB
                                         * per process, shared by its
                                         * threads -- see
                                         * vms_proc_find_or_err(). */
    uint32_t            vms_pid;        /* VMS-style PID */
    /* The cluster-visible EPID's local half (rd vms-97c9): the census-pinned
     * 16-bit process portion the DLM composes with this node's LIVE CSID
     * slot for body[20:24] -- the wire never carries vms_pid or the Linux
     * pid. Minted at registration by the kernel-core allocator (src/kernel-
     * core/vms_dlm_epid.h), shared by an image-activation CONTINUE (one VMS
     * process, one cluster-visible id), 0 = none (the codec then refuses
     * the frame -- an un-mintable identity is honest, never aliased). */
    uint32_t            epid_local;

    /*
     * Executive-resident identity. This is the whole point of the
     * process table: prcnam lives here, in the executive, so it is
     * visible to every other process and survives execve() (the pid
     * key does not change across image activation).
     *
     * uic is derived by the executive from the task's credentials at
     * registration -- never supplied by the process, which must not be
     * able to declare its own UIC. Protected by vms_proc_hash_lock.
     */
    char                prcnam[VMS_PRCNAM_SIZE];
    uint32_t            uic;            /* (group << 16) | member */

    /*
     * The JOB this process belongs to (vms-aba, LNM$JOB residency). A VMS
     * job is a top-level process (an interactive login, or a detached
     * process) plus every subprocess it spawns -- SPAWN's child stays in
     * the parent's job (OpenVMS DCL Dictionary, SPAWN; System Services
     * Reference, $CREPRC's JOBCTL parameter). job_id is set exactly once,
     * at registration (see vms_proc_parent_job_id() in vms_module.c): a
     * task whose real parent is ALREADY a registered VMS process inherits
     * that parent's job_id -- true whether this registration is an image-
     * activation CONTINUE of the very same VMS process, or a genuinely new
     * PCB (a SPAWNed subprocess). A task with no registered parent (the
     * top of a job tree: an interactive session's first process, a
     * detached process, PID 1) becomes its own job root: job_id is set to
     * its own freshly assigned vms_pid, exactly as a new VMS job's ID is
     * the PID of the process that started it. NEVER supplied by the
     * caller -- derived from task_struct ancestry, the same discipline as
     * uic.
     */
    uint32_t            job_id;

    /*
     * Authenticated user name (vms-2b8). Empty until an identity is
     * stamped by VMS_IOCTL_SETIDENT, which is the LOGINOUT path: a
     * process does not choose its user name any more than it chooses
     * its UIC. Read back by every other process through $GETJPI, which
     * is what makes it an identity rather than a self-description.
     *
     * LOCKING: username and uic are read by proc_fill_info() and
     * find_by_name() under vms_proc_hash_lock, and the privilege masks
     * are read and written by vms_access.c under mode_lock. An identity
     * is one indivisible fact -- a reader must never see this process's
     * new user name beside its old privilege mask -- so
     * vms_ioctl_setident() takes BOTH, hash_lock OUTER then mode_lock,
     * and that is the only place the two are held together. Nothing
     * takes them in the opposite order.
     */
    char                username[VMS_USERNAME_SIZE];

    /*
     * Reference to the backing PROCESS's struct pid -- task_tgid(), the
     * thread group's pid, NOT task_pid() (vms-9fc round 2). The PCB
     * belongs to the PROCESS, not to an open channel and not to a
     * thread, so it is not destroyed when /dev/vms is closed (notably
     * the implicit close at exec time) and not destroyed when one
     * thread of a multithreaded image exits. Liveness is tested through
     * this reference and dead entries are reaped lazily -- see
     * vms_proc_reap_dead().
     */
    struct pid          *pid_ref;

    /* Access mode (3a) */
    uint8_t             current_mode;   /* PSL_C_KERNEL..PSL_C_USER */
    /* JPI$_BUFIO / JPI$_DIRIO (rd vms-bd71): this process's buffered
     * (terminal, mailbox) and direct (disk, through the ACP) I/O requests,
     * counted by the executive as each completes. */
    uint32_t            io_buffered;
    uint32_t            io_direct;
    uint64_t            cur_privs;      /* current (temporary) privileges */
    uint64_t            perm_privs;     /* permanent privileges */
    uint32_t            subst_uid;      /* substrate uid the executive gave it, 0 = none (vms-ac48) */
    uint64_t            image_privs;    /* the running installed image's (vms-bdc1) */
    uint8_t             network;          /* $CREPRC PRC$M_NETWRK: a network object's server process (F$MODE NETWORK) */
    uint8_t             login_images;     /* rd vms-a2c: image activations in which SETIDENT is allowed (a login process: 2 at creation) */
    /* The login data LOGINOUT leaves for the CLI (rd vms-838b, VMS_IOCTL_LGI):
     * stored under the SETIDENT gate, read by the process's own DCL. Zero in
     * every process LOGINOUT did not log in. Under mode_lock. */
    uint32_t            lgi_flags;        /* VMS_LGI_F_* */
    uint32_t            lgi_uaf_flags;    /* SYSUAF flags, UAI$_FLAGS layout */
    char                lgi_cmd[VMS_LGICMD_SIZE]; /* login command file spec */
    spinlock_t          mode_lock;

    /*
     * Authorized JIB quota set (vms-14a). LOGINOUT copies the account's SYSUAF
     * quota cells here via VMS_IOCTL_SETIDENT, alongside username/uic/privs and
     * under the SAME hash_lock+mode_lock the rest of the identity is stamped
     * under -- one indivisible identity, never observed half-updated. quota is
     * meaningful only when quota_valid == 1; a process whose identity carried no
     * quota (a $CREPRC subprocess that did not re-read SYSUAF) has quota_valid
     * == 0 and proc_fill_info leaves VMS_PI_V_QUOTA clear (honest omission,
     * INV-6). OVMX shows the CONFIGURED quota; it does not ENFORCE/charge it
     * (enforcement is a separate facility -- vms-14a spec).
     */
    uint8_t             quota_valid;    /* 1 = quota below is sourced */
    struct vms_jib_quota quota;         /* authorized JIB quota set (SYSUAF) */

    /*
     * Controlled mode-transition pairing (vms-68f.iii, in-process image
     * activation foundation, increment (iii) -- docs/design-in-process-
     * activation.md Part II §A.1.3, §A.2.3). VMS_IOCTL_ENTER_IMAGE sets
     * image_active=1 and records the mode it descended FROM in
     * pre_image_mode; VMS_IOCTL_IMAGE_RUNDOWN requires image_active==1,
     * restores current_mode to pre_image_mode, and clears image_active.
     * That guard -- not current_mode alone -- is what makes RUNDOWN a
     * PAIRED return rather than a second way to request an arbitrary mode:
     * a process that never legitimately descended (image_active==0) cannot
     * manufacture a return leg, and a process that already returned cannot
     * replay one. Both fields are read and written entirely under
     * mode_lock, alongside current_mode itself -- no separate lock, because
     * the three are one state machine and must never be observed
     * half-updated relative to each other.
     */
    uint8_t             image_active;     /* 1 while a controlled descent is open */
    uint8_t             pre_image_mode;   /* mode to restore on IMAGE_RUNDOWN */
    uint8_t             native_page0;     /* page 0 granted once (vms-b869) */

    /* AST state (3b) - one queue per access mode */
    struct vms_ast_state ast[4];

    /*
     * Hibernate/wake + async AST-delivery wakeup (vms-feb). $HIBER blocks the
     * process in the executive on hiber_wq; it is released when a $WAKE arrives
     * (wake_pending set by vms_ioctl_wake) OR when an AST becomes deliverable
     * (vms_ast_notify_arrival broadcasts hiber_wq after an entry is queued into
     * this process's ast[] -- $DCLAST, a mailbox write-attention write, or a
     * lock completion/blocking AST). This is what makes $HIBER interruptible by
     * asynchronous AST delivery instead of a bare pause(): a process B action
     * that queues an AST into process A's queue actually wakes A to run it
     * (CLAUDE.md Rule 9 / INV-6 -- cross-process, through the executive).
     *
     * wake_pending is a STICKY SINGLE BIT, matching VMS's PCB$V_WAKEPEN: a
     * $WAKE that precedes $HIBER makes the next $HIBER fall straight through,
     * and one pending wake satisfies exactly one $HIBER (VSI System Services
     * Reference, $WAKE/$HIBER). It is set under hiber_lock and consumed (test-
     * and-cleared) by vms_ioctl_hiber, which is the SAME lock hiber_wq is paired
     * with -- so a wake set under hiber_lock is never lost against a waiter that
     * dropped hiber_lock only inside exec_cv_wait.
     */
    wait_queue_head_t   hiber_wq;
    spinlock_t          hiber_lock;
    uint8_t             wake_pending;

    /* Event flags (3c) */
    struct vms_ef_state ef;

    /* Lock manager (3d) */
    struct list_head    locks;          /* all locks held by this process */
    int                 lock_count;
    spinlock_t          lock_list_lock;

    /*
     * I/O channels (device table, vms-d0b). A channel is this
     * process's handle on a device that the EXECUTIVE owns -- the
     * device itself is not per-process, only the channel to it is.
     * Released when the process's executive state is torn down, which
     * is what drops the device's reference count and its ownership.
     */
    struct list_head    channels;       /* struct vms_channel */
    uint32_t            next_chan;      /* channel number allocator */
    spinlock_t          chan_lock;

    /*
     * Mailbox channels (executive-resident MBAn:, vms-d44). A separate
     * list from `channels` above because a mailbox is not a
     * struct vms_device row (see src/kernel/vms_mbx.c's header) -- but the
     * SAME channel-number space: mailbox channels are also drawn from
     * next_chan under chan_lock, exactly like device channels, because on
     * real VMS a process's channels are one number space regardless of
     * device kind. vms_ioctl_dassgn() (vms_devtab.c) checks `channels`
     * first and falls back to this list, so $DASSGN is one ioctl for
     * either kind.
     */
    struct list_head    mbx_channels;   /* struct vms_mbx_chan */

    /*
     * INET pseudo-device channels (executive-resident BGn:, vms-527). A
     * separate list, same chan_lock and next_chan counter as the device and
     * mailbox channels above (vms_bg.h) -- a BG channel carries a host-kernel
     * `struct socket *` a generic device row has no field for, exactly as a
     * mailbox channel carries a message queue, so it gets its own per-process
     * binding (struct vms_bg_chan, src/kernel/vms_bg.c). Released at process
     * teardown by vms_bg_release_all().
     */
    struct list_head    bg_channels;    /* struct vms_bg_chan */

    /*
     * L2 (raw datalink) socket handles (vms-7eb, auth slice of vms-1e4). A
     * separate list, NOT drawn from next_chan/chan_lock -- an L2 handle is an
     * OVMX-local number, not a $ASSIGN channel (see vms_l2.h's NAMING note):
     * L2 is not a VMS device class, so $DASSGN never touches it. A dedicated
     * lock, same posture as p0_lock/p1_lock: this list has no ordering
     * dependency on chan_lock's contents. Released at process teardown by
     * vms_l2_release_all().
     */
    struct list_head    l2_channels;    /* struct vms_l2_handle */
    spinlock_t          l2_lock;
    uint32_t            l2_next_handle; /* last L2 handle number minted for
                                         * this process, under l2_lock (the
                                         * substrate-neutral vms_l2.c, rd
                                         * vms-9394) */

    /*
     * Files-11 (ODS-2) ACP file-class channels (vms-149, epic vms-208). A
     * separate list, same chan_lock and next_chan counter as the device,
     * mailbox and BG channels above -- a file channel is bound to a mounted
     * ODS-2 volume in the executive-global mount table, not a struct vms_device
     * row, so it gets its own per-process binding (struct vms_acp_chan,
     * src/kernel-core/vmsfs_acp.c). vms_ioctl_dassgn() (vms_devtab.c) falls back
     * to vms_acp_dassgn() for it; released at process teardown by
     * vms_acp_release_all().
     */
    struct list_head    file_channels;  /* struct vms_acp_chan */

    /*
     * The job's terminal (vms-d0b). "" until VMS_IOCTL_SETTERM records
     * one, which the executive only does from a channel this process
     * already holds to a device of class DC$_TERM -- so the name is a
     * device name out of the executive's own table, never a string the
     * process supplied.
     *
     * LOCKING: written and read under vms_proc_hash_lock, alongside
     * prcnam, uic and username. It is read by proc_fill_info(), which
     * every $GETJPI and $PROCSCAN row goes through.
     */
    char                terminal[VMS_DEVNAM_SIZE];

    /*
     * P0 program-region extent (vms-68f.i, in-process image activation
     * foundation). [p0_base, p0_limit) is the VA range VMS_IOCTL_P0_MAP
     * last registered for this process; both zero while no image is
     * mapped into P0. See the struct vms_procinfo comment in
     * vms_ioctl.h for what this ioctl pair does and does not claim.
     *
     * A dedicated lock rather than mode_lock or hash_lock: this is
     * accounting for a fact userspace already established (the P0
     * window mmap), not a decision the executive is enforcing, and it
     * has no ordering dependency on either of those locks' contents.
     */
    uint64_t            p0_base;
    uint64_t            p0_limit;
    spinlock_t          p0_lock;

    /*
     * P1 control-region extent (vms-68f.ii, in-process image activation
     * foundation, increment (ii)). [p1_base, p1_limit) is the VA range
     * VMS_IOCTL_P1_MAP last registered for this process; zero until
     * registered. See the struct vms_procinfo comment in vms_ioctl.h for
     * what this ioctl does and does not claim.
     *
     * A DEDICATED LOCK, DELIBERATELY SEPARATE FROM p0_lock -- this is the
     * mechanism, not decoration, behind "P0 deleted on rundown, P1
     * survives": vms_ioctl_p0_unmap() (vms_p0.c) takes p0_lock and touches
     * only p0_base/p0_limit, so it cannot observe or clear p1_base/
     * p1_limit even by accident of lock scope. A shared lock would not by
     * itself break the invariant, but a shared CLEAR PATH would -- keeping
     * the fields under separate locks makes that a structural fact rather
     * than a discipline someone has to remember while editing vms_p0.c.
     */
    uint64_t            p1_base;
    uint64_t            p1_limit;
    spinlock_t          p1_lock;

    /*
     * Virtual address space record (rd vms-bc53, vms_va.c): the ranges
     * $EXPREG/$CRETVA created for this process and their PGFLQUOTA charge.
     * NULL until the first VMS_IOCTL_VA; va_lock serialises every VA
     * service for the process (it sleeps: the services map/unmap pages).
     */
    struct vms_va_space *va;
    struct mutex        va_lock;

    /*
     * Image completion status -- the executive half of $EXIT/$STATUS
     * (vms-f60d). When an activated image finishes (its port crt0's
     * main() returns, or it calls SYS$EXIT explicitly), IMGACT records
     * the returned VMS condition value here through VMS_IOCTL_SETEXIT.
     * That value IS the process's $STATUS: the full longword is the
     * condition value, bit<0> (STS$M_SUCCESS) is the success/fail bit
     * and bits<2:0> (STS$V_SEVERITY) are the severity, exactly as
     * $STATUS/$SEVERITY report them (VSI OpenVMS DCL Dictionary; System
     * Services Reference, $EXIT). It lives in the executive rather than
     * in the image's own memory for the same reason prcnam/username do:
     * so it survives the image and is a fact the invoking CLI (and an
     * authorized reader through VMS_IOCTL_GETEXIT) can observe, not a
     * value only the exiting image ever saw.
     *
     * has_exit_status distinguishes "recorded the condition value 0"
     * (a legal, even/warning-severity value) from "no image has exited
     * yet" -- a reader must never have to guess that from a zero, the
     * same discipline as vms_procinfo.redacted.
     *
     * Guarded by vms_proc_hash_lock, alongside prcnam/username/terminal:
     * VMS_IOCTL_GETEXIT reads another process's recorded status under
     * that lock (gated by vms_proc_may_read, like $GETJPI).
     */
    uint32_t            exit_status;      /* recorded image completion $STATUS */
    uint8_t             has_exit_status;  /* 1 once SETEXIT recorded a value */
    /* rd vms-ff24: the completion an image task of this process recorded and
     * ended with (it shares this process's VMS PID). The process's completion
     * when this row records none of its own; never read as this row's own. */
    uint8_t             has_inh_status;
    uint32_t            inh_status;

    /*
     * /NOWAIT subprocess-exit completion registration (vms-e9a B1,
     * docs/design-libspawn-ovmx.md §3b). Lives on the CHILD's PCB: a parent
     * that spawned this subprocess /NOWAIT (LIB$SPAWN with efn/astadr) arms it
     * through VMS_IOCTL_SPAWN_NOTIFY, and vms_ioctl_setexit() delivers it -- set
     * the parent's completion event flag and/or queue the parent's completion
     * AST -- when THIS process records its exit status. One-shot: compl_armed is
     * cleared as the notification is delivered. All fields guarded by
     * vms_proc_hash_lock, the same lock exit_status is written under, so the
     * exit and its notification are one indivisible event.
     */
    uint8_t             compl_armed;      /* 1 = a parent awaits this proc's exit */
    uint8_t             compl_acmode;     /* access mode to queue the AST at */
    uint32_t            compl_parent_pid; /* VMS PID to notify on exit */
    uint32_t            compl_parent_linux_pid; /* ... and the task that armed it (rd vms-e70f) */
    uint32_t            compl_efn;        /* parent EF to set, or VMS_EF_NONE */
    uint64_t            compl_astadr;     /* parent completion AST routine (0=none) */
    uint64_t            compl_astprm;     /* parameter for the completion AST */
    /* $CREPRC's termination mailbox (rd vms-6d9): MBA<unit>:, 0 = none. The
     * executive writes the process's termination message into it when it is
     * deleted (vms_proc_termination_mailbox), and, for DCL's image task, a
     * CTRL/Y message when DCL's CTRL/Y AST fires (vms_proc_ctrly_image). */
    uint32_t            term_mbx_unit;

    /*
     * The process lifecycle (rd vms-9f32). owner_vms_pid is the VMS process
     * that created this one (0: none -- a job root, a detached process).
     * termrec[] holds how this process's ended subprocesses ended: rundown
     * posts one record to the OWNER's PCB when a process is deleted, and only
     * that owner reads it (GETEXIT of its own child, SPAWN_NOTIFY), once. It is
     * the plumbing behind the creator's completion -- never a way for anyone
     * to read a process that no longer exists ($GETJPI of a deleted PID is
     * SS$_NONEXPR). Guarded by vms_proc_hash_lock.
     */
    uint32_t            owner_vms_pid;
    /* The creating TASK (rd vms-e70f): an image task (CONTINUE) shares its
     * creator's VMS PID, so the PID alone does not say which row created this
     * process; the termination record goes to the task that did. */
    uint32_t            owner_linux_pid;
    struct vms_termrec  termrec[VMS_TERMREC_MAX];
    uint32_t            termrec_next;

    /*
     * CLI invocation context -- the executive source for IMGACT's
     * cliflag / cli_util->get_command_line (vms-f60d, ovmx_activation.h).
     * cli_present is the cliflag: 1 iff this image was invoked from a
     * CLI (DCL). cli_command is the invoking DCL command line, length
     * cli_length (no trailing NUL required within the count; a NUL is
     * still kept for C readers). An image inherits both from its
     * invoking CLI's PCB at VMS_IOCTL_REGISTER_CONTINUE time
     * (vms_proc_continue_identity), the same inheritance path as
     * uic/username/privs -- so DCL sets the context once (SETCLI) and
     * every image it activates reads it back (GETCLI) from the
     * executive, never from a Linux env-var shim (conductor ruling,
     * INV-6). Same hash_lock as the identity fields.
     *
     * OVMX DESIGN CHOICE (CLAUDE.md Rule 8): the 256-byte command-line
     * bound matches the classic 255-character DCL command line the
     * OpenVMS User's Manual documents; the byte layout of the ioctls
     * carrying it is OVMX's own (public docs give the semantics of a
     * CLI command line and $CLI callbacks, not a wire format).
     */
    uint8_t             cli_present;      /* cliflag: invoked from a CLI/DCL */
    uint16_t            cli_length;       /* length of cli_command in bytes */
    char                cli_command[VMS_CLI_CMDLINE_SIZE];

    /* $SETDFPROT: the process default file protection (VMS_IOCTL_DFPROT); inherited at
     * REGISTER_CONTINUE like identity. dfprot_set == 0 means "never set": reads report
     * VMS_DFPROT_INITIAL. Same hash_lock as the identity fields. */
    uint16_t            dfprot;
    uint8_t             dfprot_set;

    /* $SETDDIR: the process default directory (VMS_IOCTL_DDIR); inherited at
     * REGISTER_CONTINUE like dfprot. "" = never set. Same hash_lock. */
    char                ddir[VMS_DDIR_SIZE];

    /* $SET_PROCESS_PROPERTIESW parse style (VMS_IOCTL_PPROP, rd vms-b9c):
     * PARSE_STYLE$C_TRADITIONAL (0) or _EXTENDED (1). parse_style_perm is the
     * process's permanent style, parse_style_image the current image's; a new
     * image (REGISTER_CONTINUE) starts at the permanent one. Same hash_lock. */
    uint8_t             parse_style_perm;
    uint8_t             parse_style_image;

    /* The process rights list (VMS_IOCTL_RIGHTS, vms-7d5a): identifiers held besides
     * the UIC, matched by the ACP's ACL check. Inherited at REGISTER_CONTINUE with the
     * privilege mask. Same hash_lock as the identity fields. */
    uint32_t            rights_id[VMS_RIGHTS_MAX];
    uint32_t            rights_attr[VMS_RIGHTS_MAX];
    uint32_t            rights_n;
    /* Base priority (VMS_IOCTL_PRI, vms-768); pri_set == 0 reads as VMS_PRI_DEFAULT. */
    uint8_t             pri_base;
    uint8_t             pri_set;

    struct rcu_head     rcu;
};

/* ================================================================
 * Device table (executive-resident I/O database)
 *
 * One entry per device on the node, created by the executive and
 * visible to every process. See vms_devtab.c.
 * ================================================================ */

struct vms_device {
    struct list_head    list;           /* in vms_device_list */
    char                devnam[VMS_DEVNAM_SIZE];
    uint32_t            devclass;       /* DC$_ device class */
    uint32_t            devtype;        /* device type code; 0 = Unknown */

    /*
     * shareable mirrors the word the oracle prints in SHOW DEVICE/FULL's
     * status clause. It decides whether a channel confers ownership, so
     * it is not decoration. MEASURED, ~/vax OpenVMS VAX V7.3, node VAX2
     * (docs/oracle/vax73-terminal-device.md section 7):
     *   "Device NLA0: ... record-oriented device, shareable, mailbox
     *    device."                                  -> shareable
     *   "Terminal TTA0: ... is online, record-oriented device, carriage
     *    control."                                 -> not shareable
     */
    uint32_t            shareable;      /* 1 = "shareable" in the status clause */

    /*
     * OWNERSHIP AND ALLOCATION ARE TWO DIFFERENT THINGS, and both are
     * measured (docs/oracle/vax73-terminal-device.md section 7):
     *
     *  - A channel to a NON-shareable device that nobody owns makes the
     *    assigner the OWNER, with no allocation. TTA0: went from
     *    Owner "" / refcount 0 to Owner "SYSTEM" / refcount 1 on a bare
     *    OPEN/WRITE, and its status clause still said only "is online,
     *    record-oriented device, carriage control" -- no "allocated".
     *  - A channel to a SHAREABLE device confers nothing. The same DCL
     *    sequence on NLA0: left Owner "" with the reference count
     *    moving 2 -> 3 -> 2.
     *  - $ALLOC sets `allocated`, and it is the only thing that does.
     *  - Ownership without allocation ends when the owner returns its
     *    last channel (CLOSE -> Owner "", refcount 0) or dies
     *    (STOP CHANHOLD -> Owner "", refcount 0). An ALLOCATION outlives
     *    the channel until $DALLOC or the owner's death.
     *
     * refcnt is the device's "Reference count": one per assigned channel
     * plus one for an outstanding allocation. Implicit ownership costs
     * no reference (TTA0: one channel -> refcount 1, owned).
     */
    uint32_t            allocated;      /* 1 while $ALLOC'd to owner_* */
    uint32_t            owner_pid;      /* VMS pid of the owner, 0 = unowned */
    pid_t               owner_linux_pid;
    uint32_t            owner_uic;
    uint32_t            refcnt;

    uint32_t            errcnt;
    uint64_t            opcnt;

    /* Terminal state (devclass == DC$_TERM) */
    uint64_t            devchar;        /* VMS_TTC_* */
    uint32_t            devchar_dev;    /* DEV$M_* characteristics (vms-de3a) */
    uint32_t            devchar2;       /* DEVCHAR2; only DEV$M_NNM is recorded (rd vms-1f7) */
    uint32_t            devbufsiz;      /* DVI$_DEVBUFSIZ */
    uint32_t            width;
    uint32_t            page;
    uint32_t            perm_width;     /* PERMANENT width / page (rd vms-d900) */
    uint32_t            perm_page;

    /*
     * The terminal CLASS DRIVER instance (rd vms-f8c, src/kernel-core/
     * vms_tt.c): non-NULL while a port -- the substrate tty behind the
     * executive's line discipline -- is attached to this row. Set and cleared
     * under `lock` by vms_devtab_tt_attach/_detached only; `tt_hold` keeps a
     * withdrawn row alive until the instance is freed (vms_devtab_tt_release).
     */
    struct vms_tt      *tt;
    uint32_t            tt_hold;        /* the class driver instance still names this row */
#define VMS_DEVICE_HAS_TT 1

    /*
     * Disk backing (devclass == DC$_DISK, vms-3e8). The Linux block device
     * this unit was enumerated from at module init -- "vda" for DKA0:, "vdb"
     * for DKA100:, and so on. Empty and zero for every non-disk device (the
     * console has no backing block device). This is what lets a process
     * resolve a VMS unit to the block device it must open (MOUNT, vms-651)
     * without scanning /sys/block itself: the fact lives here, in the
     * executive (CLAUDE.md Rule 11). Set once at init, before /dev/vms
     * exists, and read (under `lock`) by vms_ioctl_disk_resolve().
     */
    char                backing[VMS_BACKING_SIZE];
    uint32_t            backing_major;
    uint32_t            backing_minor;

    /*
     * MSCP-SERVED (FC-P7.1). 1 for a unit the disk class driver entered from a
     * REAL discovery walk on another cluster member: the bytes are NOT on this
     * node and `backing` is deliberately empty. This is the executive state
     * DVI$_MSCP_SERVED (dvidef.h 0x0073) projects; it is never set for a
     * locally enumerated disk.
     */
    uint32_t            mscp_served;

    /*
     * Ethernet backing (devclass == DC$_SCOM, vms-9d2). The host network
     * interface this LAN unit (ETH0:) was enumerated from at module init --
     * "eth0", "enp0s1", whatever the host names its primary non-loopback
     * Ethernet net device, sourced through the GENERIC netdev abstraction so it
     * is driver-agnostic (virtio-net in the QEMU runtime, e1000, a real NIC on
     * bare metal all land the same way). link_up is the carrier state observed
     * at enumeration. Empty/zero for every non-Ethernet device.
     *
     * NEVER SURFACED TO A VMS PROGRAM (INV-4). Unlike `backing` above (which a
     * process reads via vms_ioctl_disk_resolve to MOUNT a disk), there is no
     * ioctl that hands `netif` back: it is the executive's own record of which
     * real interface ETH0: fronts, for the IP stack layered over it later
     * (vms-527) to bind to. A VMS program sees ETH0:, never "eth0".
     */
    char                netif[VMS_NETIF_SIZE];
    uint32_t            link_up;

    /*
     * RTAn: DYNAMIC TERMINAL (rd vms-f881, design faithful-sessions-and-
     * network-subsystems.md §3.2). 1 for a unit vms_devtab_add_terminal()
     * entered -- distinguishes it from the console (also DC$_TERM, but
     * created at module init and never dynamic) so
     * vms_devtab_remove_terminal() can never delete OPA0: or a row another
     * facility owns, exactly as `mscp_served` above guards
     * vms_devtab_remove_served_disk(). `backing` (above) doubles as this
     * unit's PTY record when devclass == DC$_TERM and this flag is set --
     * the short native name (e.g. "pts7"), not a full path, matching the
     * disk-backing convention.
     */
    uint32_t            dynamic_term;

    /*
     * WITHDRAWN, DELETION DEFERRED TO THE LAST REFERENCE (rd vms-1875). Set by
     * vms_devtab_remove_terminal() / vms_devtab_remove_served_disk() when the
     * facility that minted a dynamic unit withdraws it while channels (or an
     * allocation) still hold it -- e.g. a network session's daemon tearing down
     * its RTAn: before the LOGINOUT process bound to it has exited. The unit is
     * then unlinked and freed by whichever release drops `refcnt` to zero
     * (device_release_channel / the dealloc paths), never while a channel's
     * `dev` pointer can still reach it. The same last-reference rule
     * vms_mbx.c's delete_pending applies to a $DELMBX'd mailbox. Guarded by
     * `lock`, read/written with vms_device_list_lock also held.
     */
    uint32_t            withdrawn;

    /*
     * The SSH-pre-authenticated user name a network daemon vouched for this
     * RTAn: (rd vms-65b), stamped by VMS_IOCTL_TERM_SETLOGIN and read back by
     * the $CREPRC(LOGINOUT) child bound here (VMS_IOCTL_TERM_GETLOGIN). Empty
     * unless a privileged daemon stamped it. Written/read under `lock`.
     */
    char                netlogin_user[VMS_USERNAME_SIZE];
    char                tt_accpornam[VMS_TT_ACCPORNAM_SIZE]; /* RTAn: remote port info (vms-2166) */

    /*
     * Every channel currently assigned to this device, by any process.
     * The device has to know this to decide when implicit ownership
     * ends: it ends when the owner has no channel left, not when any
     * channel is returned.
     */
    struct list_head    chanlist;       /* of vms_channel.devlink */

    spinlock_t          lock;
};

/* A process's handle on a device. */
struct vms_channel {
    struct list_head    list;           /* in vms_proc->channels */
    struct list_head    devlink;        /* in vms_device->chanlist */
    uint32_t            chan;
    pid_t               owner_linux_pid;/* process holding this channel */
    struct vms_device   *dev;
    uint8_t             acmode;         /* access mode $ASSIGN was issued from
                                         * (0-3). Image rundown (vms-68f.v)
                                         * deassigns channels owned at USER
                                         * mode; inner-mode channels are
                                         * process-permanent. See
                                         * vms_proc_rundown_channels(). */
};

/* ================================================================
 * Global module state
 * ================================================================ */

/* Process hash table (keyed by linux PID) */
#define VMS_PROC_HASH_BITS  10
extern DECLARE_HASHTABLE(vms_proc_hash, VMS_PROC_HASH_BITS);
extern spinlock_t vms_proc_hash_lock;

/* Lock ID allocator and tree */
extern struct rb_root vms_lock_id_tree;
extern spinlock_t vms_lock_id_lock;
extern uint32_t vms_next_lock_id;

/* Resource hash table */
#define VMS_RES_HASH_BITS   10
extern DECLARE_HASHTABLE(vms_res_hash, VMS_RES_HASH_BITS);
extern spinlock_t vms_res_hash_lock;

/* Common event flag cluster list */
extern struct list_head vms_common_ef_list;
extern spinlock_t vms_common_ef_lock;

/* ================================================================
 * Process lookup
 * ================================================================ */

struct vms_proc *vms_proc_find(pid_t pid);
struct vms_proc *vms_proc_find_or_err(void);

/* rd vms-bbde: the ONE kernel-core dispatch table -- service-id -> handler,
 * shared by the Linux and NetBSD entries (src/kernel-core/vms_proctab.c).
 * Substrate-only families stay entry-side; the resolver exceptions
 * (ESTABLISH/CREPRC_SYNC/CLUSTER_DIAG) stay verbatim at the entries. */
long vms_core_dispatch(struct vms_proc *proc, unsigned long cmd, unsigned long arg);
/*
 * Register a process. Takes NO privilege argument (vms-2b8): the
 * authorized mask is derived from the task's real credentials inside,
 * never requested by the caller.
 */
/* The VMS process ID is assigned by the executive (vms-2b8), so there is
 * no vms_pid parameter to pass: read proc->vms_pid afterwards. */
void vms_proc_free(struct vms_proc *proc);
/* Tear down an entry the caller has ALREADY unlinked under
 * vms_proc_hash_lock (the unlink is the ownership claim). */
void vms_proc_free_claimed(struct vms_proc *proc);

/* Drop table entries whose backing task no longer exists. */
/* The two halves of process deletion around the substrate's release (rd vms-9f32). */
void vms_proc_termination_capture(struct vms_proc *victim,
                                  struct vms_termination *t);
void vms_proc_termination_post_locked(const struct vms_termination *t);
void vms_proc_termination_mailbox(const struct vms_termination *t);
void vms_proc_ctrly_image(uint32_t vms_pid, uint32_t arming_task);

/* Deliver a /NOWAIT spawn completion for a subprocess reclaimed WITHOUT a
 * recorded exit (SIGKILL/crash), synthesizing an abnormal $STATUS (vms-2a4).
 * Caller holds vms_proc_hash_lock and has already unlinked `child`. */
void vms_proc_deliver_abnormal_completion(struct vms_proc *child);

/* ================================================================
 * Subsystem ioctl handlers
 * ================================================================ */

/* Access mode (3a) */
long vms_ioctl_setmode(struct vms_proc *proc, unsigned long arg);
/* Controlled mode-transition pair (vms-68f.iii): the CHMx/REI-equivalent
 * DCL uses to enter an image (Supervisor -> User) and to run it down
 * (User -> Supervisor). See vms_ioctl.h's VMS_IOCTL_ENTER_IMAGE/
 * VMS_IOCTL_IMAGE_RUNDOWN comment for why this is not just SETMODE twice. */
long vms_ioctl_enter_image(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_image_rundown(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_substrate_id(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_power(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_netcfg(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_kfe(struct vms_proc *proc, unsigned long arg);
/* rd vms-bdc1: installed-image privileges at activation (vms_access.c) */
uint64_t vms_kfe_exec_privs(const void *img);
void vms_proc_image_privs(struct vms_proc *proc, uint64_t img_privs);
void vms_proc_image_activated(struct vms_proc *proc, uint64_t img_privs);
int vms_kfe_exec_is(const void *img, const char *name);   /* rd vms-15c9 */
long vms_ioctl_native_page0(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_getmode(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_setprv(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_chkpriv(struct vms_proc *proc, unsigned long arg);

/* AST delivery (3b) */
long vms_ioctl_dclast(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_setast(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_deliverast(struct vms_proc *proc, unsigned long arg);

/*
 * Async AST-delivery wakeup (vms-feb). Called by every executive path that
 * queues an AST entry into `proc`'s ast[] -- $DCLAST, a mailbox write-attention
 * write (vms_mbx.c) and the lock manager's completion/blocking ASTs
 * (vms_lock.c) -- AFTER the entry is on the queue, to wake a $HIBER waiter so
 * it drains and runs the routine. Takes proc->hiber_lock internally; callers
 * must NOT hold it, and must not hold an ast_state->lock across the call.
 */
void vms_ast_notify_arrival(struct vms_proc *proc);
/* An executive wait a deliverable AST ends, the I/O it serves staying
 * outstanding (rd vms-b24; vms_ast.c). The waiter lives on the waiting
 * thread's stack; the object that will complete it links it under the
 * object's lock and calls vms_ast_waiter_wake() under that lock. */
struct vms_ast_waiter {
    struct vms_proc *proc;      /* the waiting process */
    int              woken;     /* the object completed; under proc->hiber_lock */
};
#define VMS_AST_WAIT_ASTPEND 1
int  vms_ast_wait(struct vms_ast_waiter *w);
void vms_ast_waiter_wake(struct vms_ast_waiter *w);

/*
 * Is an AST deliverable to `proc` at or outside `cur_mode`? Same bound as
 * vms_ioctl_deliverast (an enabled, non-empty queue at mode >= cur_mode). Used
 * by vms_ioctl_hiber as half of its wait predicate. Takes each ast_state->lock
 * briefly; caller holds proc->hiber_lock (order hiber_lock OUTER).
 */
int vms_ast_has_deliverable(struct vms_proc *proc, uint8_t cur_mode);

/* Hibernate / wake ($HIBER/$WAKE, executive-resident -- vms-feb). */
long vms_ioctl_hiber(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_wake(struct vms_proc *proc, unsigned long arg);

/* Event flags (3c) */
/* Set a resolvable event flag on an ARBITRARY target proc and wake its waiters
 * -- the cross-process completion-EF primitive (vms-e9a B1) the /NOWAIT spawn
 * exit path uses to set the PARENT's flag from the CHILD's exit. Returns 0 if
 * set, -1 if `efn` does not resolve on `target`. */
int vms_ef_set_for(struct vms_proc *target, uint32_t efn);
long vms_ioctl_setef(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_clref(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_waitfr(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_wflor(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_wfland(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_readef(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_ascefc(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_dacefc(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_dlcefc(struct vms_proc *proc, unsigned long arg);

/* Lock manager (3d) */
long vms_ioctl_enq(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_deq(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_convert(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_getlki(struct vms_proc *proc, unsigned long arg);
/* In-kernel volume-synchronization lock for the Files-11 ACP (vms-233): an
 * EX-mode $ENQ on a per-volume resource, enqueued directly in the caller's
 * ioctl context (no /dev/vms round-trip). Release with a zero lkid is a no-op. */
uint32_t vms_lock_acp_vol_ex(struct vms_proc *proc, const char *resnam,
                             uint32_t *lkid_out, int *intr_out);
uint32_t vms_lock_acp_vol_release(struct vms_proc *proc, uint32_t lkid);
/*
 * THE RMS FILE-ACCESS LOCK, taken by the EXECUTIVE on RMS's behalf (rd
 * vms-326). The resource is 'RMS$' + the 6-byte file id + 0x02 + the 12-byte
 * space-padded volume label + three NULs, at UIC group 0 / access mode 1
 * (EXECUTIVE) -- the identity THIS FUNCTION assigns, because the access mode is
 * part of the resource's identity and a user-mode caller that could claim mode
 * 1 could forge another's file locks. `lkmode`/`flags` are RMS's own sharing
 * decision and LCK$M_* (NOQUEUE for the immediate SS$_NOTQUEUED that becomes
 * RMS$_FLK). SS$_BADPARAM, counted (vms_lock_rms_file_enq_no_label), when the
 * volume has no label and so no name can be built -- there is no second-best
 * name. Release with vms_lock_acp_vol_release. See vms_lock.c and
 * src/kernel-core/vms_rms_lockname.h.
 */
uint32_t vms_lock_rms_file_enq(struct vms_proc *proc,
                               uint16_t fid_num, uint16_t fid_seq,
                               uint8_t fid_rvn, uint8_t fid_nmx,
                               const char *label, uint32_t label_len,
                               uint32_t lkmode, uint32_t flags,
                               uint32_t *lkid_out);
uint32_t vms_lock_rms_file_enq_no_label(void);
uint32_t vms_lock_rms_file_release(struct vms_proc *proc, uint32_t lkid);
/*
 * THE XQP'S PER-FILE SERIALIZATION LOCK (rd vms-d63): "F11B$s" + the file
 * number, a sub-lock of an NL lock on `vresnam` (the volume's "F11B$v" +
 * label, `vresnam_len` counted bytes) taken in the caller's process, both at
 * (UIC group 0, KERNEL mode); the sub-lock PW with LCK$M_VALBLK, its granted
 * value block copied to `vb_out` (16 bytes). Release both with
 * vms_lock_acp_file_ser_release, which writes `vb` as the $DEQ of a PW holder
 * does. See vms_lock.c and src/kernel-core/vms_f11b_ser.h.
 */
uint32_t vms_lock_acp_file_ser(struct vms_proc *proc, const char *vresnam,
                               uint32_t vresnam_len, uint32_t fidnum,
                               uint8_t *vb_out, uint32_t *par_lkid_out,
                               uint32_t *lkid_out);
uint32_t vms_lock_acp_file_ser_release(struct vms_proc *proc, uint32_t par_lkid,
                                       uint32_t lkid, const uint8_t *vb);
/* The STANDING per-volume lock a faithful MOUNT holds for the whole mount life
 * (vms-25e): an NL-mode $ENQ on the F11B$v<label> resource, held from $MOUNT to
 * $DISMOUNT as the cluster-registration presence marker (not serialization).
 * Released with vms_lock_acp_vol_release. See vms_lock.c. */
uint32_t vms_lock_acp_vol_standing(struct vms_proc *proc, const char *resnam,
                                   uint32_t *lkid_out, int *remote_out);
/*
 * DLM resource-directory + mastering (vms-ci.5 DB). Read-only diagnostic:
 * report the directory node, the mastering node and the granted-lock count
 * for a resource name, so the local-master scaffolding is observable against
 * a real /dev/vms (tests/qemu/test_kmod_resdir.c) rather than asserted from a
 * hand-set structure.
 */
long vms_ioctl_get_resmaster(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_dlm_member_depart(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_dlm_get_granted(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_dlm_enum_waits(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_CLUSTER_MEMBER_GET (rd vms-551, re-pointed by FC-P3.9): SHOW
 * CLUSTER's read, projecting the CONNECTION MANAGER's own CLUB/CSB table
 * (vms_devtab.c). The SET/CLEAR mutators the retired userspace daemon used to
 * populate a module-global mirror with are DELETED, block and all -- nothing
 * outside the executive can assert membership, because there is no setter. */
long vms_ioctl_cluster_member_get(struct vms_proc *proc, unsigned long arg);
/*
 * FC-P0.9: the ONE per-node struct vms_cluster instance (design SS3.9 rule 3:
 * "no globals except one per-node struct vms_cluster passed explicitly").
 * VMS_IOCTL_CLUSTER_DIAG_PORT is the first ioctl to need it; later cluster
 * ioctls (CLUSTER_START/STOP, CLUSTER_DIAG_CSB/_CONN/_LOCK, $GETSYI) call
 * this SAME accessor rather than each keeping its own pointer. Defined in
 * vms_lock.c, on every substrate. `struct vms_cluster` itself is opaque here
 * on purpose -- only a caller that includes vms_cluster.h can dereference it.
 */
struct vms_cluster;
struct vms_cluster *vms_cluster_node(void);
/* FC-P3.8: $SETCLUEVT's process-death safety hook. `cl` stays opaque here (no
 * vms_cluster.h include needed by this substrate .c) -- vms_cnxman.c clears
 * its one $SETCLUEVT registration if it belongs to `proc`, so a delivery can
 * never reach a freed struct vms_proc. Called from vms_proc_free_claimed(). */
void vms_cnxman_proc_gone(struct vms_cluster *cl, void *proc);
/* VMS_IOCTL_CLUSTER_DIAG_PORT (FC-P0.9): the port's SDA SHOW PORT-equivalent
 * diagnostics read, against vms_cluster_node()'s real vms_pe.c objects. */
long vms_ioctl_cluster_diag_port(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_CLUSTER_DIAG_CONN (FC-P2.4): SCS's SDA SHOW CONNECTIONS-equivalent
 * diagnostics read -- the SCS-wide view and one CDT row per call, projected
 * from vms_cluster_node()'s real vms_scs.c objects under the fork mutex. */
long vms_ioctl_cluster_diag_conn(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_CLUSTER_DIAG_CSB (FC-P3.8): the connection manager's own CLUB/CSB
 * projection, against vms_cluster_node()'s real vms_cnxman.c objects. */
long vms_ioctl_cluster_diag_csb(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_CLUSTER_DIAG_JOIN (E69): the connection manager's JOIN TRANSITION
 * RING plus the join FSM's live state, projected together under the fork mutex
 * against vms_cluster_node()'s real vms_cnxman.c objects. Read-only; the
 * executive has no console log, so this is how the lab sees what the join did. */
long vms_ioctl_cluster_diag_join(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_CLUSTER_DIAG_DLM (rd vms-94c): the lock manager's WIRE ARM,
 * projected under the fork mutex from vms_cluster_node()'s real struct
 * vms_dlm_scs. The half of the cross-node proof a packet capture cannot give:
 * which executive's arm emitted the op-0x03/op-0x04 on the segment. */
long vms_ioctl_cluster_diag_dlm(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_CLUSTER_SETCLUEVT (FC-P3.8): $SETCLUEVT's executive-side
 * registration against vms_cluster_node()'s struct vms_cnxman. */
long vms_ioctl_cluster_setcluevt(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_CLUSTER_GETSYI (FC-P3.9): $GETSYI's cluster item codes, projected
 * from the CLUB by cluster_api_getsyi_project() (vms_cluster_api.c). */
long vms_ioctl_cluster_getsyi(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_SYSGEN_LOAD (FC-P0.10): STARTUP.EXE's own case of SYSBOOT --
 * loads the cluster SYSGEN parameters + CLUSTER_AUTHORIZE into
 * vms_cluster_node()'s real struct vms_cluster.params (vms_cluster_sysgen.c). */
long vms_ioctl_sysgen_load(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_CLUSTER_START (FC-P0.11; join semantics FC-P3.9): SYSINIT's
 * ordering in one call -- fork thread, vms_pe_start(), vms_scs_start(),
 * vms_cnxman_start() -- against vms_cluster_node()'s real struct vms_cluster
 * (vms_devtab.c), returning the executive's own cluster state. */
long vms_ioctl_cluster_start(struct vms_proc *proc, unsigned long arg);
/* VMS_IOCTL_CLUSTER_STOP (rd vms-abd): CLUSTER_START's twin -- the clean
 * departure. Announces at the SCS layer (a DISCONNECT_REQ per open connection,
 * bounded-drained) before taking the stack down in reverse order. */
long vms_ioctl_cluster_stop(struct vms_proc *proc, unsigned long arg);
/* vms-94c (DLM epic vms-7fa rung 1): the cross-node DLM RECEIVE handler and its
 * ioctl wrapper. Rung 1 delivers a decoded remote DLM request TO the handler,
 * which returns SS$_UNSUPPORTED (no fabricated cross-node grant, INV-6). */
uint32_t vms_lock_dlm_xnode_dispatch(struct vms_proc *proc,
                                     struct vms_dlm_xnode_args *req);
long vms_ioctl_dlm_xnode(struct vms_proc *proc, unsigned long arg);

/*
 * This node's cluster system ID (CSID) for the DLM (vms-ci.5 DB).
 *
 * LOCAL SCAFFOLDING: a single-node "cluster of one". The value is an OVMX
 * local default (an insmod module parameter, default non-zero -- 0 is
 * reserved for "unmastered"); the real CSID is assigned by the connection
 * manager at cluster join, which will feed it in 0.4 (vms-ci.5 DC). It is
 * never a claim of a VMS-authentic CSID layout (CLAUDE.md Rule 8).
 */
extern uint32_t vms_local_csid;

/*
 * The static DLM directory membership vector (dlm_member_csids /
 * dlm_member_count, rd vms-1bba) is GONE with FC-P4.3. The membership a
 * directory resolves over is the connection manager's CLUB, indexed by the
 * cluster's own wire-carried resource hash through the Lock Directory Weight
 * Vector (src/kernel-core/vms_dlm_ldwv.h); the lock engine reaches it through
 * the injected dir_resolve/dir_generation ops (src/kernel-core/vms_dlm_proxy.h).
 * An insmod-supplied member list was a second, drifting copy of a fact the
 * executive already holds -- and it was only ever consumed by the exec_jhash
 * directory this item deleted.
 */

/* Device table (executive-resident I/O database) */
long vms_ioctl_assign(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_dassgn(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_getdvi(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_devscan(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_ttsetmode(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_alloc(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_dalloc(struct vms_proc *proc, unsigned long arg);
/*
 * Resolve a DISK unit to its backing Linux block device (vms-3e8). Read-only:
 * reports the vda/vdb/... name and dev_t the executive enumerated the unit
 * from at module init, so a process (MOUNT, vms-651) need never scan
 * /sys/block itself. SS$_NOSUCHDEV / SS$_IVDEVNAM as in the header.
 */
long vms_ioctl_disk_resolve(struct vms_proc *proc, unsigned long arg);

/*
 * Dynamic terminal units -- RTAn: create / delete / resolve (rd vms-f40).
 * The PRODUCT door to vms_devtab_add_terminal()/_remove_terminal() below: an
 * inbound DECnet SET HOST (Session Control object 42) mints its virtual
 * terminal through the executive, and $CREPRC resolves the device NAME it was
 * given to the substrate that backs it. See struct vms_terminal_args in
 * vms_ioctl.h for the full reasoning. Defined in kernel-core/vms_devtab.c.
 */
long vms_ioctl_term_create(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_term_delete(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_term_resolve(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_term_setlogin(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_term_getlogin(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_term_setrpi(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_term_getrpi(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_term_setchar(struct vms_proc *proc, unsigned long arg);
/*
 * Internal (non-ioctl) twin of disk_resolve for an in-executive caller: the
 * Files-11 ODS-2 ACP $MOUNT (vms-127) resolves a canonical disk-unit name to its
 * backing (major,minor) so it can read the home block/SCB and validate the
 * volume. SS$_NORMAL / SS$_NOSUCHDEV / SS$_IVDEVNAM. Defined in kernel-core.
 */
/* rd vms-1f64: 1 if the device table holds a unit by this counted name,
 * 0 if not, -1 if the bytes are not a device name (vms_devtab.c). */
int vms_devtab_name_present(const uint8_t *name, uint32_t len);
uint32_t vms_devtab_disk_backing(const char *devnam,
                                 uint32_t *major_out, uint32_t *minor_out);
/*
 * Record ONE genuine device I/O error against the disk unit whose backing block
 * device is (major,minor) -- the WRITER for the per-device errcnt SHOW ERROR and
 * F$GETDVI(...,"ERRCNT") read (rd vms-5f82). Called from the ACP block-I/O path
 * (kernel-core/vmsfs_acp.c) only on a real failure return from
 * exec_blockdev_read_block/write_block; never speculatively (INV-6). Defined in
 * kernel-core, on every substrate.
 */
void vms_devtab_note_io_error(uint32_t major, uint32_t minor);
/*
 * Set (mounted != 0) or clear DEV$M_MNT in a unit's DEVCHAR -- the bit VMS's
 * MOUNT sets and DISMOUNT clears (rd vms-0504). Called only by the Files-11
 * ACP under vms_acp_vol_lock as it publishes/removes a mounted volume.
 * Defined in kernel-core, on every substrate.
 */
void vms_devtab_set_mounted(const char *devnam, int mounted);
/*
 * FC-P0.9: PEA0:'s discovery of the same NIC ETH0: was already bound to at
 * boot, and PEA0:'s entry into the device table once the port glue has
 * actually opened it. Both internal (non-ioctl): `netif` is INV-4 and never
 * crosses /dev/vms. SS$_NORMAL / SS$_BADPARAM / SS$_NOSUCHDEV / SS$_INSFMEM.
 * Defined in kernel-core (vms_devtab.c), on every substrate.
 */
uint32_t vms_devtab_eth0_netif(char *out, uint32_t outsz);
int vms_devtab_add_pea(const char *netif);
#if defined(OVMX_KTEST_FAULT_INJECT)
/*
 * TEST-ONLY: arm block-I/O fault injection for the QEMU-test vms.ko so a real
 * ACP block op can be made to FAIL (exactly as a bad sector would) and the real
 * errcnt accounting observed. Compiled in ONLY when src/kernel/Makefile defines
 * OVMX_KTEST_FAULT_INJECT (never in the bootable executive). Armed from the
 * Linux module rind (vms_module.c module_param); count 0 = disarmed.
 */
void vmsfs_acp_test_arm_bdev_fault(uint32_t major, uint32_t minor, uint32_t count);
#endif
/* The job-to-terminal binding. Lives with the channel machinery because
 * its argument is a channel; the value it writes is process-table
 * state (struct vms_proc::terminal). */
long vms_ioctl_setterm(struct vms_proc *proc, unsigned long arg);

/* Process table (executive-resident PCB directory) */
long vms_ioctl_setprn(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_getjpi(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_procscan(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_setident(struct vms_proc *proc, unsigned long arg);
/* A creator-given DETACHED identity, stamped by the executive (vms_proctab.c) */
void vms_proc_apply_ticket_identity(struct vms_proc *proc, const char *username,
                                    uint32_t uic, uint64_t privs);
/*
 * $EXIT / $STATUS and CLI invocation context (vms-f60d) -- the executive
 * half of IMGACT's crt0 return path (ovmx_activation.h). SETEXIT records
 * the returned condition value as the process's image completion $STATUS;
 * GETEXIT reads it back (self, or another process gated by
 * vms_proc_may_read like $GETJPI). SETCLI records the invoking CLI command
 * line + cliflag; GETCLI reads the caller's own CLI context. See the PCB
 * fields exit_status/cli_command above and vms_proctab.c.
 */
long vms_ioctl_setexit(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_getexit(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_setcli(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_getcli(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_dfprot(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_ddir(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_pprop(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_lgi(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_rights(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_pri(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_brkauth(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_procctl(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_creprc_pcb(struct vms_proc *proc, unsigned long arg);
/* rd vms-416d: $CREPRC's creation record (proc NULL for ARRIVE/HOLD) */
long vms_ioctl_creprc_sync(struct vms_proc *proc, unsigned long arg);
void vms_creprc_sync_init(void);
void vms_creprc_sync_cleanup(void);
long vms_ioctl_pql_load(struct vms_proc *proc, unsigned long arg);   /* rd vms-89dd8 */
/* Substrate half of creator-driven creation (rd vms-c43): vms_module.c (Linux),
 * vms_netbsd.c (NetBSD). */
uint32_t vms_proc_create_for(struct vms_proc *creator, uint32_t child_pid, uint32_t kind,
                             const char *uname, uint32_t uic, uint64_t privs,
                             uint32_t *vms_pid_out);
/* /NOWAIT subprocess-exit completion arm (vms-e9a B1). */
long vms_ioctl_spawn_notify(struct vms_proc *proc, unsigned long arg);
/* Construct the SYSTEM identity onto the caller (vms-a17e) -- the
 * OPA0:-style counterpart to vms_ioctl_setident() that takes no
 * caller-supplied username/uic/privs; see VMS_SYSTEM_UIC's comment. */
long vms_ioctl_establish_system(struct vms_proc *proc, unsigned long arg);
/*
 * The boot task's PCB (rd vms-2a5): made only by ESTABLISH_SYSTEM's one call,
 * for a task with none (proc NULL); every other PCB is made by its creator
 * (vms_proc_create_for). Substrate half; returns NULL on allocation failure.
 */
struct vms_proc *vms_proc_create_boot_task(void);

/* May `caller` read `target`'s identity? Oracle-pinned rule -- see the
 * definition in vms_proctab.c and docs/oracle/vax73-privileges.md §5. */
bool vms_proc_may_read(const struct vms_proc *caller,
                       const struct vms_proc *target);

/*
 * P0 program region (vms-68f.i, in-process image activation foundation).
 * Records/clears [p0_base, p0_limit) for the calling process; see
 * vms_p0.c and the struct vms_p0_args comment in vms_ioctl.h.
 */
long vms_ioctl_p0_map(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_p0_unmap(struct vms_proc *proc, unsigned long arg);

/* Process virtual address space: $EXPREG/$CRETVA/$DELTVA (rd vms-bc53, vms_va.c). */
struct vms_va_space;
long vms_ioctl_va(struct vms_proc *proc, unsigned long arg);
void vms_va_release(struct vms_proc *proc);

/* System time, $GETTIM/$GETUTC/$SETIME (rd vms-642, kernel-core/vms_systime.c). */
void vms_systime_init(void);
void vms_systime_cleanup(void);
uint64_t vms_systime_now(void);
long vms_ioctl_systime(struct vms_proc *proc, unsigned long arg);

/*
 * P1 control region (vms-68f.ii, in-process image activation foundation,
 * increment (ii)). Records [p1_base, p1_limit) for the calling process;
 * no unmap -- see vms_p1.c and the struct vms_p1_args comment in
 * vms_ioctl.h for why P1 has no rundown counterpart.
 */
long vms_ioctl_p1_map(struct vms_proc *proc, unsigned long arg);

/* Logical name tables (executive-resident LNM$SYSTEM/GROUP/JOB, vms-d37) */
long vms_ioctl_lnm_define(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_lnm_delete(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_lnm_getscope(struct vms_proc *proc, unsigned long arg);
/*
 * Arena accessors for the host char device's mmap handler (vms-d61). The
 * substrate-agnostic facility (src/kernel-core/vms_lnm.c) owns and writes the
 * arena; the Linux rind's vms_lnm_mmap (vms_module.c) reads the base+size back
 * through these and does the mmap-time mapping (remap_vmalloc_range + clearing
 * VM_MAYWRITE) itself, so the mm coupling never enters the portable facility.
 * vms_lnm_arena_base() returns NULL until vms_lnm_init() has run.
 */
void *vms_lnm_arena_base(void);
size_t vms_lnm_arena_size(void);

/* Mailboxes (executive-resident MBAn:, vms-d44) */
long vms_ioctl_mbx_create(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_mbx_assign(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_mbx_write(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_mbx_read(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_mbx_delmbx(struct vms_proc *proc, unsigned long arg);
/*
 * Register a write-attention AST on a mailbox channel (vms-9003). When another
 * process writes to the mailbox, the executive queues the AST into THIS
 * process's AST queue -- real cross-process delivery, the same queue $DCLAST
 * and the lock manager use (vms_ast.c). One-shot; re-arm with another call.
 */
long vms_ioctl_mbx_set_wrtattn(struct vms_proc *proc, unsigned long arg);
/* $CHECK_ACCESS-shaped: may ANOTHER process read/write a mailbox (rd vms-046). */
long vms_ioctl_mbx_chkacc(struct vms_proc *proc, unsigned long arg);
/* That process's UIC + enabled privileges, under the $GETJPI read rule. */
uint32_t vms_proc_access_identity(const struct vms_proc *caller, uint32_t vms_pid,
                                  uint32_t *uic, uint64_t *privs);
/*
 * Release one mailbox channel by number, for vms_ioctl_dassgn()'s fallback
 * when `chan` is not in proc->channels. Returns 0 if `chan` named a
 * mailbox channel (released), or -ENOENT if it did not (so the generic
 * $DASSGN can report SS$_IVCHAN itself).
 */
int vms_mbx_dassgn(struct vms_proc *proc, uint32_t chan);
/* $GETDVI of a mailbox unit (rd vms-a66e; vms_mbx.c) */
uint32_t vms_mbx_devinfo(const char *devnam, struct vms_devinfo *info);
/* Give back every mailbox channel a dying process holds. */
void vms_mbx_release_all(struct vms_proc *proc);
/* The termination mailbox (rd vms-6d9). */
int  vms_mbx_proc_holds_unit(struct vms_proc *proc, uint32_t unit);
void vms_mbx_exec_post(uint32_t unit, uint32_t owner_vms_pid, const void *msg,
                       uint32_t len, int atomic);

/*
 * Files-11 (ODS-2) ACP -- channel + mount front-end (vms-149, epic vms-208;
 * src/kernel-core/vmsfs_acp.c). $MOUNT/$DISMOUNT of an ODS-2 volume into the
 * executive-global mounted table, and $ASSIGN of a file-class channel bound to
 * a mounted volume. See vms_acp.h and docs/design-files11-acp-executive.md §4.
 */
long vms_ioctl_acp_mount(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_acp_dmount(struct vms_proc *proc, unsigned long arg);
/* Enumerate this node's standing cluster-registrable system locks (vms-1f4): one
 * entry (resname + local lkid + mode) per mounted volume holding its F11B$v lock.
 * A READ of real lock state for scsd's directory-rebuild registration. */
long vms_ioctl_dlm_enum_standing(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_acp_assign(struct vms_proc *proc, unsigned long arg);
/*
 * IO$_ACCESS / IO$_DEACCESS (vms-204): open a file by name or by FID on a
 * file-class channel, building its VBN->LBN window; release it. See vms_acp.h
 * and docs/design-files11-acp-executive.md §4.2.
 */
long vms_ioctl_acp_access(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_acp_deaccess(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_acp_flock(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_acp_acpcontrol(struct vms_proc *proc, unsigned long arg);
/*
 * IO$_READVBLK / IO$_WRITEVBLK (vms-c60): virtual-block transfer on an accessed
 * file channel through its window; a write past EOF triggers an implicit extend
 * (BITMAP.SYS allocation + FH2 grow). See vms_acp.h and design §4.2.
 */
long vms_ioctl_acp_readvb(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_acp_writevb(struct vms_proc *proc, unsigned long arg);
/*
 * IO$_CREATE / IO$_DELETE / IO$_MODIFY (vms-5303): the ACP file-operation
 * umbrella -- allocate a file header from INDEXF.SYS, enter a versioned
 * directory record, deallocate a header + its blocks, extend/truncate/write
 * attributes. func-dispatched on VMS_ACP_FOP_*; see vms_acp.h.
 */
long vms_ioctl_acp_fileop(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_acp_getvol(struct vms_proc *proc, unsigned long arg);  /* vms-e6f: $GETDVI volume items */
/*
 * Release one file-class channel by number, for vms_ioctl_dassgn()'s fallback
 * when `chan` is neither a device nor a mailbox channel. Returns 0 if `chan`
 * named a file channel (released), or -ENOENT if it did not.
 */
int vms_acp_dassgn(struct vms_proc *proc, uint32_t chan);
/* Give back every file-class channel a dying process holds. */
void vms_acp_release_all(struct vms_proc *proc);
void vms_acp_init(void);
void vms_acp_cleanup(void);

/*
 * INET pseudo-device (executive-resident BGn:, vms-527). The BGn: driver is
 * Linux host-kernel-socket glue (src/kernel/vms_bg.c), so unlike the mailbox
 * (which lives in the substrate-agnostic kernel-core) it is NOT called from
 * kernel-core: vms_module.c dispatches its ioctls and calls vms_bg_release_all
 * at process teardown directly, keeping kernel-core free of the host socket
 * API.
 */
long vms_ioctl_bg_create(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_setmode(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_setmode_icmp(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_setmode_udp(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_connect(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_send(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_recv(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_deaccess(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_dassgn(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_pollfd(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_getname(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_sockopt(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_iflist(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_routes(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_select(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_bind(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_listen(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_accept(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_bg_materialize_fd(struct vms_proc *proc, unsigned long arg);
/* Give back every BG channel (and its host socket) a dying process holds. */
void vms_bg_release_all(struct vms_proc *proc);
/*
 * Copy PARENT's open BGn: channels into a just-registering CHILD PCB (executive
 * fork/exec inheritance, vms-3bf) -- the fd-inheritance analogue: same channel
 * NUMBERs, the one host socket SHARED by reference. Caller holds
 * vms_proc_hash_lock (keeps parent alive); child is not yet published.
 */
void vms_bg_inherit(struct vms_proc *child, struct vms_proc *parent);

/*
 * L2 (raw datalink) socket surface (vms-7eb, auth slice of vms-1e4; vms_l2.h).
 * The facility (src/kernel-core/vms_l2.c) is substrate-neutral since rd
 * vms-9394 and also builds into the NetBSD vms.kmod; on this substrate its
 * exec_l2_* seam is an AF_PACKET socket (exec_kbackend_linux.h), and
 * vms_module.c dispatches its ioctls and calls vms_l2_release_all at process
 * teardown directly. Unlike
 * BGn: there is no fork/exec inheritance for L2 handles in this increment --
 * out of scope for the auth-gate slice (vms-1e4); a process that forks starts
 * with none, exactly as a freshly registered process does today.
 */
long vms_ioctl_l2_open(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_l2_send(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_l2_recv(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_l2_close(struct vms_proc *proc, unsigned long arg);
long vms_ioctl_lan_sense(struct vms_proc *proc, unsigned long arg);   /* rd vms-d3cd */
/* Give back every L2 handle (and its host socket) a dying process holds. */
void vms_l2_release_all(struct vms_proc *proc);


/* Subsystem init/cleanup */
int vms_lock_init(void);
void vms_lock_cleanup(void);
void vms_eflag_init(void);
void vms_eflag_cleanup(void);
int vms_devtab_init(void);
void vms_devtab_cleanup(void);
/*
 * Enter ONE disk unit the SUBSTRATE enumerated, for a substrate whose disks the
 * shared /dev/vd* probe cannot name (rd vms-618 -- NetBSD/vax MSCP units). On
 * Linux, vms_devtab_probe_disks() calls this too for the non-virtio-blk
 * families it enumerates itself (SATA/SCSI /dev/sd*, NVMe /dev/nvmeNn1 --
 * vms-ddc / vms-47d, bare-metal device-native naming); declared here so the
 * shared facility source keeps one prototype on every substrate.
 */
int vms_devtab_add_disk(const char *devnam, const char *backing,
                        uint32_t backing_major, uint32_t backing_minor);

/*
 * Enter / withdraw ONE MSCP-SERVED disk unit (FC-P7.1). The bytes live on
 * another cluster member: the row has NO local backing and carries
 * mscp_served, which is what DVI$_MSCP_SERVED reads. Called from the cluster
 * fork context by the disk class driver (src/kernel-core/vms_mscp_cl.c), never
 * from module init. See vms_devtab.c for the full contract.
 */
int vms_devtab_add_served_disk(const char *devnam);
int vms_devtab_remove_served_disk(const char *devnam);

/*
 * rd vms-4822: a served row's block identity. Its backing pair is
 * (VMS_DEVTAB_SERVED_MAJOR, a served-unit id this table mints, never 0), so
 * the ACP's one block-I/O chokepoint routes it to the MSCP class driver.
 * 0xFFFFFFFF is no block major on either substrate (Linux majors are 12 bits;
 * NetBSD's bdevsw is indexed far below it), so the pair can never name -- and
 * so never read -- a LOCAL disk. vms_devtab_served_name() hands back the row's
 * device name for an id: 0, or -ENODEV when no served row holds it.
 */
#define VMS_DEVTAB_SERVED_MAJOR 0xFFFFFFFFu
int vms_devtab_served_name(uint32_t id, char *out, uint32_t outsz);

/*
 * Enter / withdraw ONE dynamic RTAn: terminal unit (rd vms-f881, design
 * faithful-sessions-and-network-subsystems.md §3.2/§6-P2). Unowned at
 * creation -- the session job becomes owner through its own $ASSIGN, the
 * same implicit-ownership rule every non-shareable device already enforces
 * (vms_ioctl_assign()). `pty_backing` is the short native PTY name (e.g.
 * "pts7"), recorded for provenance only -- the executive never moves bytes
 * over it. Called by the executive (design P1/P3/P4's $CREPRC / vmssshd /
 * decnetd-CTERM callers), never from module init. See vms_devtab.c for the
 * full contract.
 */
int vms_devtab_add_terminal(const char *devnam, const char *pty_backing);
int vms_devtab_remove_terminal(const char *devnam);
/* rd vms-f8c: lookups for the terminal class driver (src/kernel-core/vms_tt.c) */
struct vms_device *vms_devtab_chan_device(struct vms_proc *proc, uint32_t chan);
struct vms_tt;
uint32_t vms_devtab_tt_attach(const char *devnam, struct vms_tt *tt,
                              struct vms_device **out);
void vms_devtab_tt_detached(struct vms_device *dev, struct vms_tt *tt);
void vms_devtab_tt_release(struct vms_device *dev);
struct vms_tt *vms_devtab_tt_by_name(const char *devnam);
int vms_tt_linux_init(void);         /* src/kernel/vms_tt_linux.c */
void vms_tt_linux_exit(void);
int vms_lnm_init(void);
void vms_lnm_cleanup(void);
void vms_mbx_init(void);
void vms_mbx_cleanup(void);

/* Give back every channel a process holds (process teardown). */
void vms_proc_release_channels(struct vms_proc *proc);

/* Lock manager helpers */
void vms_proc_release_locks(struct vms_proc *proc);
void vms_proc_release_common_ef(struct vms_proc *proc);

/*
 * Image rundown (vms-68f.v, SYS$RUNDWN image-scoped release --
 * docs/design-in-process-activation.md Part II §A.2.1, §A.6.1). Each releases
 * ONLY this process's resources owned at access mode >= min_acmode (numerically
 * greater == less privileged == outer), leaving process-permanent (inner-mode)
 * state intact. Image rundown passes min_acmode = PSL_C_USER, so exactly the
 * USER-mode (image) resources are released and everything a supervisor/exec/
 * kernel-mode context owns survives -- the "P0 dies, P1 survives" split at the
 * resource level (the process-permanent P1 extent is under its own lock and is
 * never touched here). Grounding per resource class: docs/oracle/
 * image-rundown-resource-classes.md. */
void vms_proc_rundown_channels(struct vms_proc *proc, uint8_t min_acmode);
void vms_proc_rundown_locks(struct vms_proc *proc, uint8_t min_acmode);
void vms_proc_rundown_asts(struct vms_proc *proc, uint8_t min_acmode);

/* LNM$PROCESS lifetime (rd vms-ef21, src/kernel-core/vms_lnm.c + vms_proctab.c):
 * vms_lnm_rundown deletes a VMS process's process-table names at min_acmode and
 * every outer mode; vms_lnm_proc_gone applies image rundown (user mode) or
 * process deletion (all modes) for a PCB being torn down. */
void vms_lnm_rundown(uint32_t vms_pid, uint8_t min_acmode);
/* vms_lnm_forget_device deletes the LNM$SYSTEM names whose one equivalence is
 * `devnam` -- a mailbox's logical name goes when the mailbox does (vms-4a69). */
void vms_lnm_forget_device(const char *devnam);
/* rd vms-94a: the clusterwide tables (vms_lnm.c). Each applies one $CRELNT,
 * $CRELNM or $DELLNM a cluster member propagated, and returns its VMS status. */
int vms_lnm_cluster_init(void);
uint32_t vms_lnm_cluster_other_members(void);   /* vms_devtab.c */
uint32_t vms_lnm_cluster_crelnt(const char *tab, const char *parent,
                                uint32_t attr, uint8_t acmode, uint32_t promsk);
uint32_t vms_lnm_cluster_crelnm(const char *tab, const char *name,
                                uint32_t attr, uint8_t acmode, uint8_t nequiv,
                                const struct vms_lnm_equiv *eq);
uint32_t vms_lnm_cluster_dellnm(const char *tab, const char *name,
                                uint8_t acmode);
/* rd vms-94a: this node's clusterwide tables are NOT the cluster's -- a pulled
 * clusterwide logical-name database could not be decoded or applied whole, so
 * every clusterwide translation and create is refused here until a pull
 * succeeds. `reason` is an enum cnxman_lnm_db_outcome and is published in the
 * arena header for the userspace readers. */
void vms_lnm_cluster_desynchronize(uint32_t reason);
void vms_lnm_cluster_synchronized(void);
uint32_t vms_lnm_cluster_unsync(void);
void vms_lnm_proc_gone(struct vms_proc *proc);
void vms_lnm_copy_process(uint32_t from_pid, uint32_t to_pid);

/* JPI$_BUFIO for the calling process: `n` records it wrote to its terminal
 * through the port's own write path (stdio), one buffered I/O each, as a
 * record $PUT to a terminal is on VMS (probe Q.IODELTA2 W; rd vms-bd71).
 * A caller with no executive entry is not counted. */
void vms_proc_count_bufio_current(uint32_t n);
/* add to a process I/O counter (JPI$_BUFIO/DIRIO): the substrate's own
 * atomic add -- VAX has no compiler atomics a kernel module may call */
#define VMS_IO_COUNT(p, n) __atomic_fetch_add((p), (n), __ATOMIC_RELAXED)

#endif /* _VMS_INTERNAL_H */
