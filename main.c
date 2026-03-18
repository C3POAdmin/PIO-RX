#include <stdio.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"

#include "edge_delta_uart.pio.h"

// ---------------------------
// USER SETTINGS
// ---------------------------

#define RX_PIN              2
#define UART_BAUD           9600.0
#define DATA_BITS           8
#define STOP_BITS           1

// PIO timing setup:
// 2 MHz SM clock => 0.5 us/instruction
// Our steady loop is 2 instructions/decrement => 1.0 us per decrement
#define PIO_SM_HZ           2000000.0
#define LOOP_US_PER_COUNT   1.0

// idle flush:
// if line stays unchanged for this long, synthesize remaining high bits
#define IDLE_FLUSH_US       250

// ---------------------------
// UART decoder
// ---------------------------

typedef enum {
    RX_WAIT_START = 0,
    RX_DATA,
    RX_STOP
} rx_state_t;

typedef struct {
    double bit_us;
    bool current_level;          // current line level after last edge
    uint64_t last_edge_host_us;  // CPU-side time when last PIO edge event was read
    uint64_t flushed_static_us;  // how much static time has already been converted to bits

    rx_state_t state;
    uint8_t byte_accum;
    int bit_index;
    int stop_count;

    // optional drift tracking
    double min_valid_bit_us;
    double max_valid_bit_us;
} edge_uart_decoder_t;

static void decoder_init(edge_uart_decoder_t *d, bool initial_level, double baud) {
    d->bit_us = 1000000.0 / baud;
    d->current_level = initial_level;
    d->last_edge_host_us = time_us_64();
    d->flushed_static_us = 0;

    d->state = RX_WAIT_START;
    d->byte_accum = 0;
    d->bit_index = 0;
    d->stop_count = 0;

    d->min_valid_bit_us = d->bit_us * 0.80;
    d->max_valid_bit_us = d->bit_us * 1.20;
}

static void decoder_emit_byte(uint8_t b) {
    if (b >= 32 && b <= 126) {
        printf("RX byte: 0x%02X '%c'\n", b, b);
    } else {
        printf("RX byte: 0x%02X\n", b);
    }
}

static void decoder_reset_frame(edge_uart_decoder_t *d) {
    d->state = RX_WAIT_START;
    d->byte_accum = 0;
    d->bit_index = 0;
    d->stop_count = 0;
}

static void decoder_feed_bit(edge_uart_decoder_t *d, bool bit) {
    switch (d->state) {
        case RX_WAIT_START:
            // UART idle is high; start bit is low
            if (!bit) {
                d->state = RX_DATA;
                d->byte_accum = 0;
                d->bit_index = 0;
                d->stop_count = 0;
            }
            break;

        case RX_DATA:
            if (bit) {
                d->byte_accum |= (uint8_t)(1u << d->bit_index);
            }
            d->bit_index++;
            if (d->bit_index >= DATA_BITS) {
                d->state = RX_STOP;
                d->stop_count = 0;
            }
            break;

        case RX_STOP:
            if (!bit) {
                // bad stop bit / framing error -> resync immediately using this low as a new start bit
                d->state = RX_DATA;
                d->byte_accum = 0;
                d->bit_index = 0;
                d->stop_count = 0;
            } else {
                d->stop_count++;
                if (d->stop_count >= STOP_BITS) {
                    decoder_emit_byte(d->byte_accum);
                    decoder_reset_frame(d);
                }
            }
            break;
    }
}

// Convert a run of constant level for run_us microseconds into UART bit cells
static void decoder_feed_run(edge_uart_decoder_t *d, bool level, double run_us) {
    if (run_us < (d->bit_us * 0.35)) {
        // probably just edge wobble / noise
        return;
    }

    // number of bit cells this run most likely spans
    int nbits = (int)llround(run_us / d->bit_us);
    if (nbits < 1) nbits = 1;
    if (nbits > 32) nbits = 32;

    // optional gentle tracking:
    // if a run looks sane, update bit_us very slowly
    double observed_bit_us = run_us / (double)nbits;
    if (observed_bit_us >= d->min_valid_bit_us && observed_bit_us <= d->max_valid_bit_us) {
        d->bit_us = d->bit_us * 0.98 + observed_bit_us * 0.02;
    }

    for (int i = 0; i < nbits; i++) {
        decoder_feed_bit(d, level);
    }
}

// Call this when a PIO edge event arrives.
// x_value is the raw pushed X register from PIO.
static void decoder_on_edge(edge_uart_decoder_t *d, uint32_t x_value) {
    uint64_t now_us = time_us_64();

    // PIO counts down once per 1 us in the steady loop
    uint32_t delta_counts = 0xFFFFFFFFu - x_value;
    double run_us = (double)delta_counts * LOOP_US_PER_COUNT;

    // This run belonged to the PREVIOUS current_level
    decoder_feed_run(d, d->current_level, run_us);

    // Edge means line toggled
    d->current_level = !d->current_level;
    d->last_edge_host_us = now_us;
    d->flushed_static_us = 0;
}

// Optional flush:
// if the line has stayed high long enough with no new edge, synthesize high bits
// so a trailing byte can complete.
static void decoder_idle_flush(edge_uart_decoder_t *d) {
    uint64_t now_us = time_us_64();
    uint64_t static_us = now_us - d->last_edge_host_us;

    if (static_us <= d->flushed_static_us) {
        return;
    }

    uint64_t extra_us = static_us - d->flushed_static_us;

    // only flush when enough stable time has accumulated
    if (extra_us < IDLE_FLUSH_US) {
        return;
    }

    // best used for idle-high completion
    if (d->current_level) {
        decoder_feed_run(d, true, (double)extra_us);
        d->flushed_static_us += extra_us;
    }
}

// ---------------------------
// PIO setup
// ---------------------------

static void edge_delta_uart_init(PIO pio, uint sm, uint offset, uint pin) {
    pio_sm_config c = edge_delta_uart_program_get_default_config(offset);

    // jmp pin used for edge/state tracking
    sm_config_set_jmp_pin(&c, pin);

    // in pin base not strictly needed here, but harmless
    sm_config_set_in_pins(&c, pin);

    // shift config: push whole 32-bit X values
    sm_config_set_in_shift(&c, false, false, 32);

    // join disabled: normal FIFOs are fine at this low event rate
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_NONE);

    // 2 MHz state machine clock
    // PIO clock divider reduces execution speed by a constant factor. :contentReference[oaicite:1]{index=1}
    float div = (float)clock_get_hz(clk_sys) / (float)PIO_SM_HZ;
    sm_config_set_clkdiv(&c, div);

    pio_gpio_init(pio, pin);
    gpio_pull_up(pin);
    pio_sm_set_consecutive_pindirs(pio, sm, pin, 1, false);

    pio_sm_init(pio, sm, offset, &c);
    pio_sm_set_enabled(pio, sm, true);
}

// ---------------------------
// Main
// ---------------------------

int main(void) {
    stdio_init_all();
    sleep_ms(1500);

    printf("\nedge_uart_rx starting\n");
    printf("RX pin = %d, baud = %.1f\n", RX_PIN, UART_BAUD);

    PIO pio = pio0;
    uint sm = 0;
    uint offset = pio_add_program(pio, &edge_delta_uart_program);

    edge_delta_uart_init(pio, sm, offset, RX_PIN);

    // read initial line state so we know which level the first duration belongs to
    bool initial_level = gpio_get(RX_PIN);

    edge_uart_decoder_t dec;
    decoder_init(&dec, initial_level, UART_BAUD);

    printf("Initial level = %d\n", initial_level ? 1 : 0);

    while (true) {
        while (!pio_sm_is_rx_fifo_empty(pio, sm)) {
            uint32_t x_value = pio_sm_get(pio, sm);
            decoder_on_edge(&dec, x_value);
        }

        decoder_idle_flush(&dec);

        // small sleep is fine here because PIO is doing the capture
        sleep_us(50);
    }

    return 0;
}