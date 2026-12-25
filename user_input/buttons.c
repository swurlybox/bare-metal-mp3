#include "buttons.h"
#include "peripherals/exti.h"
#include "peripherals/gpio.h"

#include "setup/nvic.h"

#include <stdio.h>
 
#define EXTI0_INTERRUPT_NO  (6)
#define EXTI1_INTERRUPT_NO  (7)
#define EXTI2_INTERRUPT_NO  (8)
#define EXTI3_INTERRUPT_NO  (9)
#define EXTI4_INTERRUPT_NO  (10)
#define EXTI5_INTERRUPT_NO  (23)

#define BIT(x) (1U << (x))

static void df_hdlr(void *ctx);
static void button_exti_config(uint16_t pin);
static void buttons_tick(void);

/* NOTE: Change size and contents to add more buttons. */
#define ARR_SIZE        (6)
#define DEF_THRESH      (10)
#define DEF_TIMER_MS    (5)

/* Pin to button mapping: up, down, left, right, select, cancel */
BUTTON button_arr[ARR_SIZE] = {
    {PIN('A', 0), HIGH, IDLE, 0, 0, DEF_THRESH, df_hdlr, df_hdlr},
    {PIN('A', 1), HIGH, IDLE, 0, 0, DEF_THRESH, df_hdlr, df_hdlr},
    {PIN('B', 2), HIGH, IDLE, 0, 0, DEF_THRESH, df_hdlr, df_hdlr},
    {PIN('B', 3), HIGH, IDLE, 0, 0, DEF_THRESH, df_hdlr, df_hdlr},
    {PIN('A', 4), HIGH, IDLE, 0, 0, DEF_THRESH, df_hdlr, df_hdlr},
    {PIN('A', 5), HIGH, IDLE, 0, 0, DEF_THRESH, df_hdlr, df_hdlr}
};

void user_input_init() { 
    button_exti_config(PIN('A', 0));    /* up button        */
    button_exti_config(PIN('A', 1));    /* down button      */
    button_exti_config(PIN('B', 2));    /* left button      */
    button_exti_config(PIN('B', 3));    /* right button     */
    button_exti_config(PIN('A', 4));    /* select button    */
    button_exti_config(PIN('A', 5));    /* cancel button    */ 

    systick_set_callback(buttons_tick);  /* debounce sampling */
}

/* Debounce sampling, run from the SysTick interrupt every DEF_TIMER_MS.

    This used to run from buttons_listen() in the main loop, so its sampling
    rate depended on how often the main loop came around. During audio
    playback a single mp3 frame decode takes most of a 24ms frame, so samples
    arrived ~25ms apart instead of 5ms, a press needed ~250ms of holding to
    collect 10 consistent samples, and ordinary taps were thrown away.
    Running it from SysTick keeps the timing exact no matter how busy the
    main loop is. The algorithm itself is unchanged. */
static void buttons_tick(void) {
    static uint8_t ms = 0;
    BUTTON *button;
    uint8_t raw_signal;

    if (++ms < DEF_TIMER_MS) {
        return;
    }
    ms = 0;

    for (int i = 0; i < ARR_SIZE; i++) {
        button = &button_arr[i];
        if (button->state != BOUNCING) {
            continue;
        }

        raw_signal = gpio_read(button->pin);
        button->counter++;

        /* The new value is different from the old value, so that is one
            step towards a valid change in state. */
        if (raw_signal != button->value) {
            button->sum++;
        }

        /* Once we've collected enough samples, check the sum. */
        if (button->counter >= button->threshold) {
            /* All samples matched the old value: either the press was
                shorter than the sampling period, or the stored and actual
                states were already out of sync. No event, back to idle. */
            if (button->sum == 0) {
                button->state = IDLE;
            }

            /* All collected samples indicate a valid change of state. */
            else if (button->sum == button->counter) {
                button->value = (BUTTON_VAL) raw_signal;
                button->state = CHANGED;
            }

            /* If there was no change in state, we debounce again. */
            button->counter = 0;
            button->sum = 0;
        }
    }
}

/* Runs the handlers for events the SysTick debounce has confirmed. Called
    from the main loop, so handlers may do slow work (SD, display). */
void buttons_listen() {
    BUTTON *button;

    for (int i = 0; i < ARR_SIZE; i++) {
        button = &button_arr[i];
        if (button->state != CHANGED) {
            continue;
        }
        if (button->value == LOW) {
            button->press(NULL);
        } else {
            button->release(NULL);
        }
        button->state = IDLE;
    }
}

static void df_hdlr(void *ctx) {
    (void) ctx;
}

/* Point every press/release handler back at the no-op default. States call
    this on entry before hooking their own, so handlers from the previous
    state (e.g. LEFT/RIGHT) can't leak into the new one. */
void buttons_clear_handlers(void) {
    for (int i = 0; i < ARR_SIZE; i++) {
        button_arr[i].press = df_hdlr;
        button_arr[i].release = df_hdlr;
    }
}

/* Configure button's gpio pins for external interrupts. */
static void button_exti_config(uint16_t pin) {
    gpio_set_mode(pin, GPIO_MODE_INPUT);
    gpio_set_pupd(pin, GPIO_PU);
    exti_enable(pin, FALLING_EDGE | RISING_EDGE);

    uint8_t n;
    switch (PINNO(pin)) {
        case 0:
            n = EXTI0_INTERRUPT_NO;
            break;
        case 1:
            n = EXTI1_INTERRUPT_NO;
            break;
        case 2:
            n = EXTI2_INTERRUPT_NO;
            break;
        case 3:
            n = EXTI3_INTERRUPT_NO;
            break;
        case 4:
            n = EXTI4_INTERRUPT_NO;
            break;
        case 5:
            n = EXTI5_INTERRUPT_NO;
            break;
    }
    enable_irq(n);
}

/* Interrupt Service Routines: fired on button interrupts. */
void EXTI0_Handler() {
    EXTI->PR = BIT(0);
    if (button_arr[UP].state == IDLE) {
        button_arr[UP].state = BOUNCING;
    }
}

void EXTI1_Handler() {
    EXTI->PR = BIT(1);
    if (button_arr[DOWN].state == IDLE) {
        button_arr[DOWN].state = BOUNCING;
    }
}

void EXTI2_Handler() {
    EXTI->PR = BIT(2);
    if (button_arr[LEFT].state == IDLE) {
        button_arr[LEFT].state = BOUNCING;
    }
}

void EXTI3_Handler() {
    EXTI->PR = BIT(3);
    if (button_arr[RIGHT].state == IDLE) {
        button_arr[RIGHT].state = BOUNCING;
    }
}

void EXTI4_Handler() {
    EXTI->PR = BIT(4);
    if (button_arr[SELECT].state == IDLE) {
        button_arr[SELECT].state = BOUNCING;
    }
}

/* NOTE: Multiple interrupt sources (EXTI9-5) share this one handler.
    We'd need additional information to determine the source of the interrupt,
    but since we only have one source (EXTI-5), this is fine. */
void EXTI9_5_Handler() {
    EXTI->PR = BIT(5);
    if (button_arr[CANCEL].state == IDLE) {
        button_arr[CANCEL].state = BOUNCING;
    }
}
