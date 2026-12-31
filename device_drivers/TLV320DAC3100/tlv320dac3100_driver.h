#ifndef TLV320DAC3100_H
#define TLV320DAC3100_H

#define DAC_I2C_ADDR    (0x18)

/* send the necessary commands over i2c2 to initialize the DAC. */
void dac_init();

typedef enum { DAC_OUT_SPEAKER = 0, DAC_OUT_HEADPHONES } dac_output_t;

/* Speaker: mono (L+R)/2, headphone drivers off.
    Headphones: stereo, class-D speaker amp off. */
void dac_set_output(dac_output_t out);

/* Mute / unmute the output amps, so they don't hiss while nothing plays.
    The DAC steps its gains once per audio sample: I2S must be running, and
    keep running DAC_MUTE_MS after a mute, for the change to take effect. */
#define DAC_MUTE_MS     (5)
void dac_mute(int mute);

/* Switch output when headphones are plugged in or removed. Call from the
    main loop (not an interrupt); it rate-limits itself. */
void dac_poll_headphones(void);

/* extraneous controls: volume control, etc. */

#endif
