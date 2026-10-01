/*
 * OpenScope 2C53T — fault capture. See fault.h for why this exists.
 */

#include "fault.h"
#include "safe_mode.h"
#include "at32f403a_407.h"
/* Deliberately NOT including FreeRTOS headers: nothing in the fault path
 * may call a FreeRTOS API. See the note in fault_capture(). */

#include <stdio.h>
#include <string.h>

/* .noinit is NOLOAD in the linker script, so startup neither zeroes nor loads
 * it: the record survives a reset and can be reported on the next boot. */
volatile fault_record_t g_fault __attribute__((section(".noinit")));

/* Captured before g_fault is overwritten, so the CURRENT boot can still report
 * what the PREVIOUS one did. Only the summary outlives fault_init(). */
static bool  prev_valid;
static char  prev_summary[80];

static const char *kind_name(uint32_t k)
{
    switch (k) {
        case FAULT_KIND_HARD:       return "HARD";
        case FAULT_KIND_MEMMANAGE:  return "MEM";
        case FAULT_KIND_BUS:        return "BUS";
        case FAULT_KIND_USAGE:      return "USAGE";
        default:                    return "?";
    }
}

void fault_init(void)
{
    /* A local, not a static: nothing reads the copy after this function, and
     * SRAM is a few dozen bytes from the link limit (96 B of .bss). It costs
     * main()'s stack once, before the scheduler starts and resets the MSP. */
    fault_record_t prev;

    prev_valid = (g_fault.magic == FAULT_MAGIC);
    if (prev_valid) {
        memcpy(&prev, (const void *)&g_fault, sizeof(prev));
        snprintf(prev_summary, sizeof(prev_summary),
                 "%s pc=%08lx lr=%08lx cfsr=%08lx t=%lu %s",
                 kind_name(prev.kind),
                 (unsigned long)prev.pc, (unsigned long)prev.lr,
                 (unsigned long)prev.cfsr, (unsigned long)prev.cyccnt,
                 prev.task);
    } else {
        prev_summary[0] = '\0';
    }

    /* Keep the record for inspection but bump the boot counter so a stale
     * record is distinguishable from one produced this boot. */
    uint32_t boots = prev_valid ? prev.boot_count : 0u;
    g_fault.boot_count = boots + 1u;

    /* Enable MemManage / BusFault / UsageFault. Without these every fault
     * escalates to HardFault and the specific cause is lost — which is exactly
     * what happened to the ~55 s fault. */
    SCB->SHCSR |= (SCB_SHCSR_MEMFAULTENA_Msk |
                   SCB_SHCSR_BUSFAULTENA_Msk |
                   SCB_SHCSR_USGFAULTENA_Msk);

    /* CFSR is write-1-to-clear and nothing ever cleared it, so its bits used to
     * accumulate across every fault since reset. Clear it so the next value
     * describes ONE event. */
    SCB->CFSR  = SCB->CFSR;
    SCB->HFSR  = SCB->HFSR;

    /* Precise bus faults are much easier to attribute than imprecise ones.
     * ACTLR.DISDEFWBUF forces the write buffer off so a faulting store reports
     * at the instruction that caused it rather than several instructions later.
     * Costs a little store throughput; worth it while this bug is open.
     *
     * ACTLR is at 0xE000E008 and is not a member of SCB_Type in this CMSIS
     * version, hence the direct access. */
    *(volatile uint32_t *)0xE000E008u |= (1u << 1);

    /* DWT cycle counter — the fault handler's only timestamp source, since it
     * must not call into FreeRTOS. At 240 MHz CYCCNT wraps every ~17.9 s, so it
     * gives sub-wrap precision rather than absolute uptime; pair it with the
     * boot_count and the observed ~55 s figure. */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL  |= 1u;            /* CYCCNTENA */
}

bool fault_have_previous(void)      { return prev_valid; }
const char *fault_previous_summary(void) { return prev_summary; }

#if FAULT_RESET_ON_FAULT
/* The pause between "evidence written" and the reset: long enough that a
 * crash loop cannot spin the core hot, short next to a boot, so two crashing
 * boots still reach safe mode quickly.
 *
 * Clock: DWT->CYCCNT counts core cycles; 180 M cycles is 0.75 s at the
 * 240 MHz system_clock_config() sets. A fault before that call (only the end
 * of fault_init() and the clock switch itself run first) still has the 8 MHz
 * HICK, and the same count is then ~22 s: bounded, just slow.
 *
 * CYCCNT is used only when fault_init() left it running (DEMCR.TRCENA and
 * DWT_CTRL.CYCCNTENA both set). A debugger can stop or disable it at any
 * time, so it is only an EARLY EXIT: the loop's own iteration count is the
 * bound. Each iteration is a NOP, a decrement and a branch, plus a PPB read
 * when CYCCNT is in use: at least 3 cycles, so 60 M iterations is at least
 * 180 M cycles and the CYCCNT exit always comes first when it is counting.
 * Without CYCCNT the same 60 M iterations are the whole wait, ~0.75-1.5 s at
 * 240 MHz depending on flash wait states — not calibrated on hardware. */
#define FAULT_RESET_WAIT_CYCLES 180000000u
#define FAULT_RESET_WAIT_ITERS   60000000u

static void fault_reset_wait(void)
{
    const bool cyccnt = (CoreDebug->DEMCR & CoreDebug_DEMCR_TRCENA_Msk) != 0u &&
                        (DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) != 0u;
    const uint32_t start = cyccnt ? DWT->CYCCNT : 0u;

    for (uint32_t n = FAULT_RESET_WAIT_ITERS; n != 0u; n--) {
        if (cyccnt && (uint32_t)(DWT->CYCCNT - start) >= FAULT_RESET_WAIT_CYCLES) {
            break;
        }
        __NOP();
    }
}
#endif

void fault_stop_or_reset(void)
{
#if FAULT_RESET_ON_FAULT
    /* Count FIRST: if the rail drops during the wait (battery, PC9 already
     * low), the streak is in SRAM — or SRAM is gone, which a power cycle is
     * meant to do anyway. A plain memory write; see safe_mode_note_crash(). */
    safe_mode_note_crash();
    __DSB();

    fault_reset_wait();

    /* SYSRESETREQ, as CMSIS NVIC_SystemReset() does it: VECTKEY must
     * accompany every AIRCR write, PRIGROUP is preserved, and the DSBs make
     * sure every store above (g_fault, the streak) has completed before the
     * reset is requested and that nothing after it executes first. The reset
     * runs the factory IAP, which leaves .noinit alone (EXP-65: the
     * installer's identical SYSRESETREQ preserved g_usb_ev). */
    __DSB();
    SCB->AIRCR = (uint32_t)((0x5FAu << SCB_AIRCR_VECTKEY_Pos) |
                            (SCB->AIRCR & SCB_AIRCR_PRIGROUP_Msk) |
                            SCB_AIRCR_SYSRESETREQ_Msk);
    __DSB();
#endif
    for (;;) { }
}

/*
 * Record, then stop or reset (FAULT_RESET_ON_FAULT, fault.h). Deliberately
 * minimal and allocation-free: the record is
 * written FIRST, so if anything later in this function faults again (which is
 * how the core ends up in LOCKUP with pc=0xFFFFFFFE) the evidence is already
 * safe in .noinit.
 */
static void fault_capture(uint32_t *frame, uint32_t exc_return, uint32_t kind)
{
    g_fault.magic = 0;                    /* invalid while being written */

    g_fault.kind  = kind;
    g_fault.cfsr  = SCB->CFSR;
    g_fault.hfsr  = SCB->HFSR;
    g_fault.dfsr  = SCB->DFSR;
    g_fault.afsr  = SCB->AFSR;
    g_fault.mmfar = SCB->MMFAR;
    g_fault.bfar  = SCB->BFAR;

    g_fault.r0   = frame[0];
    g_fault.r1   = frame[1];
    g_fault.r2   = frame[2];
    g_fault.r3   = frame[3];
    g_fault.r12  = frame[4];
    g_fault.lr   = frame[5];
    g_fault.pc   = frame[6];
    g_fault.xpsr = frame[7];

    g_fault.exc_return = exc_return;
    g_fault.sp         = (uint32_t)frame;

    /* Timestamp from the DWT cycle counter, NOT from FreeRTOS.
     *
     * The first version of this called xTaskGetTickCountFromISR() here and it
     * destroyed the whole handler. That function runs
     * portASSERT_IF_INTERRUPT_PRIORITY_INVALID(), which ALWAYS fails in a fault
     * handler (priority -1/-2, above configMAX_SYSCALL_INTERRUPT_PRIORITY), and
     * this project's configASSERT calls fault_display() — i.e. it drives the
     * LCD over EXMC from inside a fault handler. That faulted again, escalated,
     * and locked the core up at 0xFFFFFFFE with the record already invalidated
     * by the magic=0 above. Measured: SHCSR showed USGFAULTACT set with
     * CFSR = UNDEFINSTR and HFSR = FORCED, and g_fault was never written.
     *
     * A fault handler must touch NOTHING but architectural state. No FreeRTOS
     * API, no LCD, no printf. DWT is a core peripheral: a plain register read
     * that cannot assert, block or fault. */
    g_fault.cyccnt = DWT->CYCCNT;

    /* The task is identified offline from `sp`: each task's stack occupies a
     * known range, so the stack the frame landed on names the task without
     * calling pcTaskGetName() — which asserts on a bad handle, and pxCurrentTCB
     * may be exactly what is corrupt. */
    g_fault.task[0] = '\0';

    __DMB();
    g_fault.magic = FAULT_MAGIC;
    __DMB();

    /* The record is complete. Non-guest builds (FAULT_RESET_ON_FAULT=0) stop
     * here: the frozen state is what we have been reading over SWD, the record
     * is in .noinit either way, and their IWDG resets the core. Guest builds
     * arm no IWDG, so stopping meant a unit nobody could reach over USB again
     * until a human intervened; they count the crash and reset instead. */
    fault_stop_or_reset();
}

/*
 * EXC_RETURN bit 2 selects which stack the core pushed the frame onto: 0 = MSP
 * (fault in a handler), 1 = PSP (fault in a task). Getting this wrong means
 * reading eight words of unrelated stack and inventing a plausible, wrong
 * answer — so it is resolved here rather than guessed at afterwards.
 */
#define FAULT_ENTRY(name, kind)                     \
    __attribute__((naked)) void name(void)          \
    {                                               \
        __asm volatile (                            \
            "tst   lr, #4              \n"          \
            "ite   eq                  \n"          \
            "mrseq r0, msp             \n"          \
            "mrsne r0, psp             \n"          \
            "mov   r1, lr              \n"          \
            "mov   r2, %0              \n"          \
            "b     fault_capture_c     \n"          \
            :: "i" (kind) : "r0", "r1", "r2"        \
        );                                          \
    }

void fault_capture_c(uint32_t *frame, uint32_t exc_return, uint32_t kind);
void fault_capture_c(uint32_t *frame, uint32_t exc_return, uint32_t kind)
{
    fault_capture(frame, exc_return, kind);
}

FAULT_ENTRY(HardFault_Handler,  FAULT_KIND_HARD)
FAULT_ENTRY(MemManage_Handler,  FAULT_KIND_MEMMANAGE)
FAULT_ENTRY(BusFault_Handler,   FAULT_KIND_BUS)
FAULT_ENTRY(UsageFault_Handler, FAULT_KIND_USAGE)
