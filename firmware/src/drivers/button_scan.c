/*
 * OpenScope 2C53T - Button Matrix Scan Driver
 *
 * Bidirectional 4x3 GPIO matrix + 3 passive buttons.
 * Extracted from stock firmware `input_and_housekeeping` at 0x08039188.
 * Hardware-confirmed on real FNIRSI 2C53T (2026-04-01).
 *
 * The TMR3 ISR scans all 15 buttons once per tick, debounces them, and
 * sends confirmed presses (and auto-repeats of the four arrows) to a
 * FreeRTOS queue as button_id_t. The tick rate is 500 Hz or 1 kHz; which
 * one is not yet measured (see "Scan tick rate" at button_scan_init()).
 *
 * The debounce/repeat state machine is a pure function,
 * button_debounce_tick(), shared by the ISR and the host test
 * (tests/test_button_scan.c); with -DBUTTON_SCAN_HOST_TEST only that pure
 * part is compiled.
 *
 * See: reverse_engineering/analysis_v120/button_map_confirmed.md
 *      reverse_engineering/analysis_v120/button_scan_algorithm.md
 */

#include "button_scan.h"

/* ═══════════════════════════════════════════════════════════════════
 * Hardware-confirmed button bit → button_id_t mapping
 *
 * Bit indices from fulltest2.c hardware test (2026-04-01):
 *   0=POWER, 1=AUTO, 2=CH1, 3=MOVE, 4=SELECT, 5=TRIGGER,
 *   6=PRM(?), 7=CH2, 8=SAVE, 9=MENU, 10=UP, 11=DOWN,
 *   12=LEFT, 13=RIGHT, 14=PLAY/PAUSE
 * ═══════════════════════════════════════════════════════════════════ */

#ifndef BUTTON_SCAN_HOST_TEST
static const button_id_t bit_to_button[15] = {
    BTN_POWER,    /* bit 0:  PC8 passive */
    BTN_AUTO,     /* bit 1:  PE2 + PC10 */
    BTN_CH1,      /* bit 2:  PC5 + PC10 */
    BTN_MOVE,     /* bit 3:  PB0 + PA8 */
    BTN_SELECT,   /* bit 4:  PC5 + PA8 */
    BTN_TRIGGER,  /* bit 5:  PA7 + PA8 */
    BTN_PRM,      /* bit 6:  PB7 passive (active HIGH, pull-down) */
    BTN_CH2,      /* bit 7:  PA7 + PE3 */
    BTN_SAVE,     /* bit 8:  PB0 + PE3 */
    BTN_MENU,     /* bit 9:  PE2 + PE3 */
    BTN_UP,       /* bit 10: PC13 passive */
    BTN_DOWN,     /* bit 11: PC5 + PE3 */
    BTN_LEFT,     /* bit 12: PA7 + PC10 */
    BTN_RIGHT,    /* bit 13: PE2 + PA8 */
    BTN_OK,       /* bit 14: PB0 + PC10 (PLAY/PAUSE = OK in our UI) */
};
#endif /* !BUTTON_SCAN_HOST_TEST */

/* ═══════════════════════════════════════════════════════════════════
 * State
 * ═══════════════════════════════════════════════════════════════════ */

/* Timing in scan ticks. Milliseconds depend on the unmeasured tick rate
 * (see "Scan tick rate" at button_scan_init()): 2 ms/tick at 500 Hz,
 * 1 ms/tick at 1 kHz. */
#define DEBOUNCE_CONFIRM  70   /* stock 0x46: 140 ms @500 Hz, 70 ms @1 kHz */
#define REPEAT_INITIAL   250   /* after confirm, before the 1st repeat: 500 / 250 ms */
#define REPEAT_INTERVAL   75   /* between repeats: 150 / 75 ms (6.7 / 13.3 per s) */
#define NUM_BUTTONS       BUTTON_SCAN_KEYS

/* Buttons that auto-repeat when held (directional navigation) */
static const uint16_t repeat_mask =
    (1 << 10) |  /* BTN_UP */
    (1 << 11) |  /* BTN_DOWN */
    (1 << 12) |  /* BTN_LEFT */
    (1 << 13);   /* BTN_RIGHT */

/* button_accel_step() thresholds, in repeat ordinals. The table with the
 * time columns for both tick rates is in button_scan.h. */
#define ACCEL_X2_FROM    5
#define ACCEL_X5_FROM   11
#define ACCEL_X10_FROM  18

/* Repeat ordinal of the last event queued per button_id_t (BTN_NONE..
 * BTN_POWER). Written by the ISR / button_scan_inject() just before the
 * queue send, read by button_event_repeats(). 16 bytes. */
#define BUTTON_ID_SLOTS  ((unsigned)BTN_POWER + 1u)
static volatile uint8_t s_event_repeats[BUTTON_ID_SLOTS];

/* ═══════════════════════════════════════════════════════════════════
 * Pure debounce / auto-repeat state machine (ISR and host test)
 *
 * The body is the pre-UX ISR loop (79fc800) with each queue send
 * replaced by "set the key's bit in the returned mask", plus the repeat
 * ordinal, which is DERIVED from the repeat counter that already existed
 * (n-th repeat <=> repeat == REPEAT_INITIAL + (n-1)*REPEAT_INTERVAL), so
 * no per-key state was added. tests/test_button_scan.c holds the pre-UX
 * loop verbatim and checks, tick by tick over randomized traces, that this
 * function emits exactly the same keys on exactly the same ticks.
 *
 * Inherited quirks, kept deliberately (changing them would change what
 * existing consumers receive):
 *  - a single not-pressed tick mid-hold resets the key, so even a one-
 *    tick contact dropout re-confirms as a NEW press 70 ticks later (and
 *    its ordinal restarts at 0);
 *  - `repeat` saturates at 0xFFFE; (0xFFFE - 250) % 75 != 0, so auto-
 *    repeat stops after 65,534 ticks of continuous hold (131 s @500 Hz,
 *    65.5 s @1 kHz) until the key is released.
 * ═══════════════════════════════════════════════════════════════════ */

uint16_t button_debounce_tick(uint16_t down,
                              uint8_t debounce[BUTTON_SCAN_KEYS],
                              uint16_t repeat[BUTTON_SCAN_KEYS],
                              uint8_t ordinal[BUTTON_SCAN_KEYS]) {
    uint16_t emit = 0;

    for (int i = 0; i < NUM_BUTTONS; i++) {
        uint16_t mask = (1 << i);
        if (down & mask) {
            if (debounce[i] < 0xFF) debounce[i]++;
            if (debounce[i] == DEBOUNCE_CONFIRM) {
                /* Confirmed press */
                emit |= mask;
                ordinal[i] = 0;
                repeat[i] = 0;
            } else if (debounce[i] > DEBOUNCE_CONFIRM && (repeat_mask & mask)) {
                /* Auto-repeat for directional buttons */
                if (repeat[i] < 0xFFFE) repeat[i]++;
                if (repeat[i] == REPEAT_INITIAL ||
                    (repeat[i] > REPEAT_INITIAL &&
                     (repeat[i] - REPEAT_INITIAL) % REPEAT_INTERVAL == 0)) {
                    unsigned n = (unsigned)(repeat[i] - REPEAT_INITIAL) / REPEAT_INTERVAL + 1u;
                    emit |= mask;
                    ordinal[i] = (n > 0xFFu) ? 0xFFu : (uint8_t)n;
                }
            }
        } else {
            debounce[i] = 0;
            repeat[i] = 0;
        }
    }

    return emit;
}

uint8_t button_accel_step(uint8_t repeats) {
    if (repeats >= ACCEL_X10_FROM) return 10;
    if (repeats >= ACCEL_X5_FROM)  return 5;
    if (repeats >= ACCEL_X2_FROM)  return 2;
    return 1;
}

uint8_t button_event_repeats(button_id_t id) {
    if ((unsigned)id >= BUTTON_ID_SLOTS) return 0;
    return s_event_repeats[id];
}

#ifndef BUTTON_SCAN_HOST_TEST

static QueueHandle_t  s_button_queue = NULL;
static volatile uint16_t s_raw_state = 0;
static uint8_t s_debounce[NUM_BUTTONS] = {0};
static uint16_t s_repeat[NUM_BUTTONS] = {0};
static uint8_t s_started = 0;

/* Scan ticks since button_scan_start(). A diagnostic, not a control: it
 * exists so the tick rate (500 Hz vs 1 kHz, see button_scan_init()) can be
 * MEASURED with the existing shell, `mem read <addr>` twice a known time
 * apart (address from `arm-none-eabi-nm build/firmware.elf | grep
 * s_scan_ticks`). Every ms figure in this driver hangs on that number. */
static volatile uint32_t s_scan_ticks = 0;

/* ═══════════════════════════════════════════════════════════════════
 * GPIO helpers — reconfigure pins each scan phase
 * ═══════════════════════════════════════════════════════════════════ */

static void pin_input_pullup(gpio_type *port, uint16_t pin) {
    gpio_init_type cfg;
    gpio_default_para_init(&cfg);
    cfg.gpio_pins = pin;
    cfg.gpio_mode = GPIO_MODE_INPUT;
    cfg.gpio_pull = GPIO_PULL_UP;
    gpio_init(port, &cfg);
}

static void pin_input_pulldown(gpio_type *port, uint16_t pin) {
    gpio_init_type cfg;
    gpio_default_para_init(&cfg);
    cfg.gpio_pins = pin;
    cfg.gpio_mode = GPIO_MODE_INPUT;
    cfg.gpio_pull = GPIO_PULL_DOWN;
    gpio_init(port, &cfg);
}

static void pin_output_pp(gpio_type *port, uint16_t pin) {
    gpio_init_type cfg;
    gpio_default_para_init(&cfg);
    cfg.gpio_pins = pin;
    cfg.gpio_mode = GPIO_MODE_OUTPUT;
    cfg.gpio_out_type = GPIO_OUTPUT_PUSH_PULL;
    cfg.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio_init(port, &cfg);
}

/* ═══════════════════════════════════════════════════════════════════
 * Matrix scan — called from TMR3 ISR
 * ═══════════════════════════════════════════════════════════════════ */

static uint16_t matrix_scan(void) {
    uint16_t events = 0;
    uint8_t row = 0;

    /* ── Passive reads ──────────────────────────────────────── */
    if (!(GPIOC->idt & (1 << 8)))   events |= 0x0001;  /* PC8: POWER */
    if (GPIOB->idt & (1 << 7))      events |= 0x0040;  /* PB7: PRM (active HIGH) */
    if (!(GPIOC->idt & (1 << 13)))  events |= 0x0400;  /* PC13: UP */

    /* ── Phase 1: Cols = output LOW, Rows = input pull-up ──── */
    pin_input_pullup(GPIOA, GPIO_PINS_7);
    pin_input_pullup(GPIOB, GPIO_PINS_0);
    pin_input_pullup(GPIOC, GPIO_PINS_5);
    pin_input_pullup(GPIOE, GPIO_PINS_2);

    pin_output_pp(GPIOA, GPIO_PINS_8);
    pin_output_pp(GPIOC, GPIO_PINS_10);
    pin_output_pp(GPIOE, GPIO_PINS_3);

    GPIOA->clr = (1 << 8);
    GPIOC->clr = (1 << 10);
    GPIOE->clr = (1 << 3);

    __NOP(); __NOP(); __NOP(); __NOP();

    if (!(GPIOA->idt & (1 << 7)))  row |= 1;
    if (!(GPIOC->idt & (1 << 5)))  row |= 2;
    if (!(GPIOB->idt & (1 << 0)))  row |= 4;
    if (!(GPIOE->idt & (1 << 2)))  row |= 8;

    /* Must be exactly one row active */
    if (row != 1 && row != 2 && row != 4 && row != 8)
        return events;

    /* ── Phase 2: Swap — Rows = output LOW, Cols = input pull-up */
    pin_input_pullup(GPIOA, GPIO_PINS_8);
    pin_input_pullup(GPIOC, GPIO_PINS_10);
    pin_input_pullup(GPIOE, GPIO_PINS_3);

    pin_output_pp(GPIOA, GPIO_PINS_7);
    pin_output_pp(GPIOB, GPIO_PINS_0);
    pin_output_pp(GPIOC, GPIO_PINS_5);
    pin_output_pp(GPIOE, GPIO_PINS_2);

    GPIOA->clr = (1 << 7);
    GPIOB->clr = (1 << 0);
    GPIOC->clr = (1 << 5);
    GPIOE->clr = (1 << 2);

    __NOP(); __NOP(); __NOP(); __NOP();

    /* Read columns, combine with row */
    if (!(GPIOE->idt & (1 << 3))) {      /* PE3 = col 1 */
        switch (row) {
            case 1: events |= 0x0080; break;  /* CH2 */
            case 2: events |= 0x0800; break;  /* DOWN */
            case 4: events |= 0x0100; break;  /* SAVE */
            case 8: events |= 0x0200; break;  /* MENU */
        }
    }
    if (!(GPIOA->idt & (1 << 8))) {      /* PA8 = col 2 */
        switch (row) {
            case 1: events |= 0x0020; break;  /* TRIGGER */
            case 2: events |= 0x0010; break;  /* SELECT */
            case 4: events |= 0x0008; break;  /* MOVE */
            case 8: events |= 0x2000; break;  /* RIGHT */
        }
    }
    if (!(GPIOC->idt & (1 << 10))) {     /* PC10 = col 3 */
        switch (row) {
            case 1: events |= 0x1000; break;  /* LEFT */
            case 2: events |= 0x0004; break;  /* CH1 */
            case 4: events |= 0x4000; break;  /* OK/PLAY */
            case 8: events |= 0x0002; break;  /* AUTO */
        }
    }

    return events;
}

/* ═══════════════════════════════════════════════════════════════════
 * TMR3 ISR — scan + debounce, once per tick (500 Hz or 1 kHz, unmeasured)
 * ═══════════════════════════════════════════════════════════════════ */

void TMR3_GLOBAL_IRQHandler(void) {
    if (!(TMR3->ists & 0x01)) return;
    TMR3->ists &= ~0x01;

    if (!s_started || s_button_queue == NULL) {
        return;
    }

    s_scan_ticks++;

    uint16_t events = matrix_scan();
    s_raw_state = events;

    /* Debounce + auto-repeat for directional buttons
     * (button_debounce_tick() above).
     *
     * Initial press fires at tick DEBOUNCE_CONFIRM.
     * For UP/DOWN/LEFT/RIGHT only: after REPEAT_INITIAL more ticks,
     * repeats fire every REPEAT_INTERVAL ticks.
     *
     * The repeat ordinal is latched per button_id_t BEFORE the send, so
     * the input task reads it with button_event_repeats() while it handles
     * that very event. Sends stay in bit order 0..14 within a tick, as
     * before.
     *
     * POWER long-press is NOT handled here — the input task polls GPIO
     * directly for the 3-2-1 countdown (see input_handler.c BTN_POWER). */
    uint8_t ordinal[NUM_BUTTONS];
    uint16_t emit = button_debounce_tick(events, s_debounce, s_repeat, ordinal);
    BaseType_t any_woken = pdFALSE;

    for (int i = 0; emit != 0 && i < NUM_BUTTONS; i++) {
        uint16_t mask = (1 << i);
        if (emit & mask) {
            button_id_t btn = bit_to_button[i];
            s_event_repeats[btn] = ordinal[i];
            xQueueSendFromISR(s_button_queue, &btn, &any_woken);
            emit &= (uint16_t)~mask;
        }
    }

    portYIELD_FROM_ISR(any_woken);
}

/* ═══════════════════════════════════════════════════════════════════
 * Public API
 * ═══════════════════════════════════════════════════════════════════ */

void button_scan_init(QueueHandle_t button_queue) {
    s_button_queue = button_queue;

    /* Ensure all GPIO clocks are enabled (A, B, C, E used by matrix) */
    crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOC_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOE_PERIPH_CLOCK, TRUE);

    /* Configure passive button pins as inputs.
     *
     * PB7 (PRM) is active-HIGH, unlike PC8/PC13 which are active-LOW. It
     * needs a PULL-DOWN so the idle state reads 0 and a press reads 1.
     * Previously this was configured pull-up (copied from fulltest2.c),
     * which made PB7 always read HIGH → press was undetectable. Working
     * config confirmed against btntest2.c @ line 176 (2026-04-01 bench test).
     */
    pin_input_pullup  (GPIOC, GPIO_PINS_8);   /* PC8: POWER (active LOW) */
    pin_input_pulldown(GPIOB, GPIO_PINS_7);   /* PB7: PRM   (active HIGH) */
    pin_input_pullup  (GPIOC, GPIO_PINS_13);  /* PC13: UP   (active LOW) */

    /* Configure TMR3: update rate = TMR3CLK / ((DIV+1) * (PR+1))
     *                              = TMR3CLK / (12000 * 20).
     *
     * Scan tick rate — UNMEASURED, two readings of the same registers:
     *  - 500 Hz if TMR3CLK = PCLK1 = 120 MHz (APB1 = HCLK/2,
     *    at32f403a_407_clock.c:79). This is what this comment used to say,
     *    and what button_scan_algorithm.md "TMR3 Configuration" assumes.
     *  - 1 kHz if the AT32, like the STM32F1, clocks APB1 timers at
     *    2 x PCLK1 whenever the APB1 prescaler is not 1:
     *    master_init_decode_diff_2026-06-13.md:463 argues this. Artery's own
     *    examples disagree with each other (rtc/lick_calibration computes
     *    TMR5 from apb1_freq * 2; tmr/oc_toggle_tmr3 only reaches its stated
     *    12 MHz counter if TMR3CLK = 120 MHz).
     * Nothing on disk settles it; s_scan_ticks above makes it a shell
     * measurement. DIV is left untouched on purpose: changing it would
     * change debounce and repeat timing for every consumer. */
    crm_periph_clock_enable(CRM_TMR3_PERIPH_CLOCK, TRUE);

    TMR3->ctrl1 = 0;
    TMR3->div   = 11999;
    TMR3->pr    = 19;
    TMR3->cval  = 0;
    TMR3->ists  = 0;
    TMR3->iden  = 0;

    nvic_irq_enable(TMR3_GLOBAL_IRQn, 5, 0);
}

/* Queue a press exactly as the matrix ISR would after debounce, for the
 * remote protocol (issue #10). Never blocks: a full queue is reported, not
 * waited on, so the caller can NAK instead of claiming the press happened.
 * POWER here is a short press only; the long-press power-off countdown is
 * polled from the GPIO by the input task and cannot be triggered remotely. */
bool button_scan_inject(uint8_t id) {
    button_id_t btn = (button_id_t)id;
    if (s_button_queue == NULL) {
        return false;
    }
    /* An injected press is a single press: ordinal 0, so a consumer never
     * accelerates on a remote key. Latched BEFORE the send because the
     * input task ("key", priority 4, main.c:1080) outranks the caller
     * ("usb_dbg", priority 2, usb_debug.c:8640) and can run and handle the
     * event inside xQueueSend. `id` comes from outside (remote protocol):
     * bounds-check it before it indexes the latch. Out-of-range ids are
     * still queued as before; only the latch write is skipped. */
    if (id < BUTTON_ID_SLOTS) {
        s_event_repeats[id] = 0;
    }
    return xQueueSend(s_button_queue, &btn, 0) == pdTRUE;
}

void button_scan_start(void) {
    s_started = 1;
    TMR3->ists = 0;
    TMR3->iden = (1 << 0);   /* Update interrupt enable */
    TMR3->ctrl1 |= (1 << 0);  /* Counter enable */
}

uint16_t button_scan_get_raw(void) {
    return s_raw_state;
}

#endif /* !BUTTON_SCAN_HOST_TEST */
