/*
 * RMPDEQ.C - the OVMX side of the rd vms-194 (e) release fire.
 *
 * ONE RELEASE FRAME PER RUN, one variable per run: the mode the lock is held
 * at when it is released. Same method as the driven arm
 * (tests/lab/captures/vms-194-release-arm-20261021/RMDEQ.MAR, the REAL-VAX
 * oracle for this measurement) and the same one-variable discipline
 * docs/cluster-protocol-spec.md 4(f).1 grounded the request's mode byte with.
 *
 *   RMPDEQ <r><name>
 *
 *     r     root lock mode digit (0 NL, 1 CR, 2 CW, 3 PR, 4 PW, 5 EX) --
 *           the mode the lock is HELD at when it is released. THE VARIABLE.
 *     name  root resource name, taken with LCK$M_SYSTEM (the arm's naming)
 *
 * The fire's shape (pre-registered in
 * tests/lab/captures/vms-194-e-fire-20261207/PLAN.md):
 *
 *   1. A real VAX (VAX1) runs the arm's RMDEQ.MAR on the same name FIRST:
 *      its acquire burst makes VAX1 the tree's master, its release leaves the
 *      tree with VAX1 mastering it and no holder.
 *   2. This program then ENQs the name at mode r -- granted by VAX1, the true
 *      master, so this node's lock is a PROXY holder's.
 *   3. A deliberate 10-second quiet gap (ten 1-second hiber wakes, the
 *      RMDEQ.MAR method) separates the acquire burst from the release burst in
 *      the capture, so the release's cells are readable without pairing logic.
 *   4. sys$deq -- THE ONE FRAME THIS PROGRAM EXISTS TO PRODUCE: an op-0x03
 *      RELEASE crossing to VAX1, the master that still answers for the name.
 *   5. The program asserts NOTHING about the lock: every read-back is the
 *      executive's own answer via sys$getlkiw (INV-6 -- nothing is echoed from
 *      the request), printed to the console as the fire's record.
 *
 * Built by the same cc -> LINK.EXE toolchain as RMHOLD.EXE (mk_rmhold_native.sh
 * pattern): a VMS-native ET_DYN image whose PT_INTERP is IMGACT.EXE, activated
 * over the ACP exactly as any customer program is. It calls the PUBLIC
 * sys$enqw / sys$getlkiw / sys$deq / sys$schdwk / sys$hiber entry points, the
 * same ones src/libvms exports to any OVMX program (EVACWL.C already ships
 * sys$deq and sys$schdwk through the same shareable).
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include <ssdef.h>
#include <descrip.h>
#include <lckdef.h>
#include <lkidef.h>
#include <iledef.h>
#include <efndef.h>
#include <starlet.h>

#define RMPDEQ_NAME_MAX   32
#define RMPDEQ_GAP_TICKS  10

/* A lock status block, laid out as $ENQ fills it (the shape every OVMX
 * program uses -- RMHOLD.C and tests/qemu/test_syssvc_getlki.c's
 * struct lksb_caller). */
struct rmpdeq_lksb {
    uint16_t lksb$w_status;
    uint16_t lksb$w_reserved;
    uint32_t lksb$l_lkid;
    char     lksb$b_valblk[16];
};

static const char *const MODE_NAME[6] = { "NL", "CR", "CW", "PR", "PW", "EX" };

static const char *mode_name(unsigned m)
{
    return m < 6 ? MODE_NAME[m] : "??";
}

/* "<r><name>" -- the mode digit first, the rest is the name (RMDEQ.MAR's
 * rest-is-the-name rule, minus the variables this fire does not vary). */
static int parse_spec(const char *spec, uint32_t *mode, char *name, size_t nlen)
{
    size_t len;

    if (spec == NULL) return 0;
    len = strlen(spec);
    if (len < 2) return 0;
    if (spec[0] < '0' || spec[0] > '5') return 0;
    *mode = (uint32_t)(spec[0] - '0');
    if (len - 1 > nlen) return 0;
    memcpy(name, spec + 1, len - 1);
    name[len - 1] = '\0';
    return 1;
}

static void descriptor_for(struct dsc$descriptor_s *d, const char *s)
{
    d->dsc$w_length  = (uint16_t)strlen(s);
    d->dsc$b_dtype   = DSC$K_DTYPE_T;
    d->dsc$b_class   = DSC$K_CLASS_S;
    d->dsc$a_pointer = (char *)s;
}

/* Everything printed below is the EXECUTIVE'S answer for this lock id, read
 * back with $GETLKIW -- never the value this program asked for (RMHOLD.C's
 * discipline, item for item). A lock the executive does not answer for is
 * reported as such -- after the release that is the ANSWER, not an error. */
struct lki_readout {
    uint32_t lockid;
    uint32_t parent;
    uint32_t pid;
    uint32_t grantcount;
    char     resnam[RMPDEQ_NAME_MAX + 1];
    uint16_t resnam_len;
    uint8_t  state[3];
    uint32_t status;
};

static uint32_t getlki_read(uint32_t lkid, struct lki_readout *r)
{
    uint16_t len_res = 0, len_state = 0, len_id = 0,
             len_par = 0, len_pid = 0, len_cnt = 0;
    ILE3 items[] = {
        { 4,                   LKI$_LOCKID,     &r->lockid,     &len_id    },
        { 4,                   LKI$_PARENT,     &r->parent,     &len_par   },
        { 4,                   LKI$_PID,        &r->pid,        &len_pid   },
        { 4,                   LKI$_GRANTCOUNT, &r->grantcount, &len_cnt   },
        { 3,                   LKI$_STATE,      r->state,       &len_state },
        { RMPDEQ_NAME_MAX,     LKI$_RESNAM,     r->resnam,      &len_res   },
        ILE3_TERMINATOR
    };

    memset(r, 0, sizeof(*r));
    r->status = sys$getlkiw(EFN$C_ENF, &lkid, items, NULL, NULL, 0, NULL);
    r->resnam_len = len_res <= RMPDEQ_NAME_MAX ? len_res : RMPDEQ_NAME_MAX;
    r->resnam[r->resnam_len] = '\0';
    if (len_state != 3) memset(r->state, 0xff, sizeof(r->state));
    return r->status;
}

static void report_lock(const char *label, uint32_t lkid)
{
    struct lki_readout r;

    if (!(getlki_read(lkid, &r) & 1)) {
        printf("RMPDEQ: %-6s lkid %08X -- $GETLKIW failed, status %%X%08X\n",
               label, (unsigned)lkid, (unsigned)r.status);
        fflush(stdout);
        return;
    }
    printf("RMPDEQ: %-6s lkid %08X res '%s' gr %s rq %s queue %u "
           "parent %08X pid %08X grantcount %u\n",
           label, (unsigned)r.lockid, r.resnam,
           mode_name(r.state[LKI$B_STATE_GRMODE]),
           mode_name(r.state[LKI$B_STATE_RQMODE]),
           (unsigned)r.state[LKI$B_STATE_QUEUE],
           (unsigned)r.parent, (unsigned)r.pid, (unsigned)r.grantcount);
    fflush(stdout);
}

static void usage(void)
{
    printf("RMPDEQ: usage: RMPDEQ <r><name>  (r = held-mode digit 0..5; "
           "name = root resource, system-wide)\n");
    fflush(stdout);
}

int main(int argc, char **argv)
{
    struct rmpdeq_lksb lksb;
    struct dsc$descriptor_s resnam;
    char name[RMPDEQ_NAME_MAX + 1];
    uint32_t mode, status;
    int i;

    memset(&lksb, 0, sizeof(lksb));

    /* LAB-ONLY default: OVMX's RUN/CREPRC does not yet carry a command line
     * to the image (vms-f60d: the executive's "launched as CLI" context field
     * is not read yet, so cliflag == 0 and decc$main derives argv[0] only --
     * measured 2026-12-08 on OVMXF0: RUN <filespec> 5F97C1EX -> usage). Until
     * that lands, the spec defaults to the fire-97c9 resource at EX. */
    {
        const char *spec = (argc >= 2) ? argv[1] : "5F97C1EX";
        if (argc < 2)
            printf("RMPDEQ: no spec on the command line -- using the lab "
                   "default '%s'\n", spec);
        if (!parse_spec(spec, &mode, name, RMPDEQ_NAME_MAX)) {
            usage();
            return SS$_BADPARAM;
        }
    }

    printf("RMPDEQ: enqueuing '%s' at %s (the held mode is the variable)\n",
           name, mode_name(mode));
    fflush(stdout);

    descriptor_for(&resnam, name);
    status = sys$enqw(EFN$C_ENF, mode, &lksb, LCK$M_SYSTEM, &resnam, 0,
                      NULL, 0, NULL, 0, 0, 0);
    if (!(status & 1)) {
        printf("RMPDEQ: $ENQW '%s' failed, status %%X%08X\n",
               name, (unsigned)status);
        fflush(stdout);
        return status;
    }

    /* The executive's own answer for what was granted -- the fire's record
     * that this node holds the lock before it releases it. */
    report_lock("granted", lksb.lksb$l_lkid);

    printf("RMPDEQ: held -- %d-second quiet gap, then the release\n",
           RMPDEQ_GAP_TICKS);
    fflush(stdout);
    {
        /* EVACWL's idiom, item for item: a negative 100ns delta for one
         * second, schedule-wakeup then hibernate. */
        static const int64_t one_sec = -10000000LL;
        for (i = 0; i < RMPDEQ_GAP_TICKS; i++) {
            sys$schdwk(0, 0, (uint64_t *)&one_sec, 0);
            sys$hiber();
        }
    }

    printf("RMPDEQ: releasing lkid %08X -- the one frame on the wire\n",
           (unsigned)lksb.lksb$l_lkid);
    fflush(stdout);
    status = sys$deq(lksb.lksb$l_lkid, NULL, 0, 0);
    if (!(status & 1)) {
        printf("RMPDEQ: $DEQ failed, status %%X%08X\n", (unsigned)status);
        fflush(stdout);
        return status;
    }
    printf("RMPDEQ: $DEQ complete\n");

    /* After the release the executive must no longer answer for the lock id.
     * An answer here would be the fire reading wrong; print it either way. */
    report_lock("post", lksb.lksb$l_lkid);

    printf("RMPDEQ: done\n");
    fflush(stdout);
    return SS$_NORMAL;
}