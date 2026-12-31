#include "tlv320dac3100_driver.h"
#include "peripherals/i2c.h"
#include "peripherals/systick.h"

#include <stdio.h>  // debugging

#define SZ  (2)

/*
void i2c_transmit(I2C_Handle *ptr, uint8_t address, uint8_t *data,
    uint32_t data_size); */

#define HP_POLL_MS  (250)

static uint8_t rd[SZ];
static dac_output_t output;
static struct timer_t hp_timer;

static void send_cmd(uint8_t reg, uint8_t dat) {
    rd[0] = reg;
    rd[1] = dat;
    i2c_transmit(I2C3, DAC_I2C_ADDR, rd, SZ);
}

/* Returns 1 if headphones are plugged in, 0 if not, -1 if the read failed.
    Register page 0 must be selected, which is how every function here
    leaves it. */
static int headphones_present(void) {
    uint8_t v;
    if (i2c_read_reg(I2C3, DAC_I2C_ADDR, 0x43, &v) != 0) {
        return -1;
    }
    /* D6-D5: 00 = none, 01 = without mic, 11 = with mic */
    return (v & 0x20) ? 1 : 0;
}

void dac_set_output(dac_output_t out) {
    send_cmd(0x40, 0x0C);       /* mute both DACs during the switch */

    send_cmd(0x00, 0x01);
    if (out == DAC_OUT_HEADPHONES) {
        send_cmd(0x20, 0x06);   /* class-D off */
        send_cmd(0x1F, 0xC6);   /* HPL/HPR on */
    } else {
        send_cmd(0x1F, 0x06);   /* HPL/HPR off */
        send_cmd(0x20, 0x86);   /* class-D on */
    }
    send_cmd(0x00, 0x00);

    /* Power up both DACs. The mono speaker is fed by the left DAC alone, so
        for the speaker that DAC plays (L+R)/2; headphones get stereo. */
    send_cmd(0x3F, out == DAC_OUT_HEADPHONES ? 0xD4 : 0xF4);
    send_cmd(0x40, 0x00);       /* unmute */
    output = out;
}

void dac_mute(int mute) {
    send_cmd(0x00, 0x01);
    send_cmd(0x28, mute ? 0x02 : 0x06);     /* HPL, 0 dB */
    send_cmd(0x29, mute ? 0x02 : 0x06);     /* HPR, 0 dB */
    send_cmd(0x2A, mute ? 0x00 : 0x04);     /* class-D, 6 dB */
    send_cmd(0x00, 0x00);
}

void dac_poll_headphones(void) {
    if (!timer_expired(&hp_timer)) {
        return;
    }
    int hp = headphones_present();
    if (hp < 0) {
        return;                 /* read failed: keep the current output */
    }
    dac_output_t want = hp ? DAC_OUT_HEADPHONES : DAC_OUT_SPEAKER;
    if (want != output) {
        dac_set_output(want);
        printf("out: %s\r\n", hp ? "headphones" : "speaker");
    }
}

void dac_init() {
    /* some delays need to be introduced to allow time for power voltages to
        ramp up. 10ns for power up, and 10ms after pll start up. */

    delay(1000);

    printf("enter dac init\r\n");


    /* 1) Define starting point:
        a) Power up applicable external hardware power supplies
        b) Set register page to 0. 
        c) Initiate SW reset (PLL is powered off as part of reset) */
        

    /* Set register page to 0. */
    send_cmd(0x00, 0x00);

    printf("hello?\r\n");

    /* Initiate SW reset */
    send_cmd(0x01, 0x01);

    /* 2) Program clock settings:
        a) Program PLL clock dividers P, J, D, R 
        b) Power up PLL
        c) Program and power up NDAC
        d) Program and power up MDAC
        e) Program OSR value
        f) Program I2S word length if required and master mode
        g) Program the processing block to be used
        h) Miscellaneous page 0 controls */

    /*  Let J=8, R=8, D=0, P=1 : gives us 98.304 MHz CODEC_CLK_IN
        Let NDAC=4, MDAC=4, DOSR=128 : gives us 48KHz DAC_fs */
    
    /* PLL_clkin: BCLK, codec_clkin: PLL_CLK */
    send_cmd(0x04, 0x07);

    /* J = 8 */
    send_cmd(0x06, 0x08);

    /* D = 0 (default) */
    /* P=1, R=8, PLL Power on */
    send_cmd(0x05, 0b10011000); 

    delay(10);

    /* NDAC = 4 */
    send_cmd(0x0B, 0b10000100);

    /* MDAC = 4 */
    send_cmd(0x0C, 0b10000100);
  
    /* DOSR = 128 (default) */
    /* I2S mode, 16-bits, Slave mode */ 
    send_cmd(0x1B, 0x00);
   
    /* Select Processing Block PRB_P1 */  
    send_cmd(0x3C, 0x01);

    /* Adaptive Filtering Mode */
    send_cmd(0x00, 0x08);
    send_cmd(0x01, 0x04);
    send_cmd(0x00, 0x00);

    /* Page 3: run the delay timer (de-pop, driver power-up) from the internal
        oscillator. It defaults to the MCLK pin, which we don't drive. */
    send_cmd(0x00, 0x03);
    send_cmd(0x10, 0x01);
    send_cmd(0x00, 0x00);

    /* 3) Program analog blocks: 
        a) Set register page to 1
        b) Program common-mode voltage (default = 1.35V) 
        c) Program headphone-specific depop settings
        d) Program routing of DAC output to the output amplifier
            (headphone/lineout or speaker)
        e) Unmute and set gain of output driver
        f) Power up output drivers */

    /* Set register page to 1 */
    send_cmd(0x00, 0x01);

    /* NOTE: read up on De-pop and routing settings */
    /* De-pop, Power on = 610ms, Step time = 3.9ms */
    send_cmd(0x21, 0x46);
  
    /* DAC_L -> left mixer amp, DAC_R -> right mixer amp. The class-D speaker
        is only fed from the left mixer amp; 0x88 would route the DACs directly
        to HPL/HPR and leave the speaker without a signal. */
    send_cmd(0x23, 0x44);

    /* HPL, HPR and class-D stay muted (their reset state) until playback
        starts: see dac_mute(). */

    /* Output drivers are powered up by dac_set_output() below. */
    /* Analog volume: HPL/HPR = -12 dB, Class-D = -9 dB. Attenuating here,
        after the DAC, also attenuates the DAC's own noise, so keep the
        digital gain high and the analog gain low. */
    send_cmd(0x24, 0x98);
    send_cmd(0x25, 0x98);
    send_cmd(0x26, 0x92);

    /* Headphone detection: MICBIAS always on at AVDD (feeds the jack's mic
        contact), detection enabled with 256ms debounce. */
    send_cmd(0x2E, 0x0B);
    send_cmd(0x00, 0x00);
    send_cmd(0x43, 0x90);

    /* 4) Let the first headphone detection settle */
    delay(500);

    /* 5) Set digital gain, then power up the output drivers and DACs for
        whichever output is in use, and unmute. */

    send_cmd(0x41, 0xEC);   /* DAC left gain = -10 dB */
    send_cmd(0x42, 0xEC);   /* DAC right gain = -10 dB */

    int hp = headphones_present();
    if (hp < 0) {
        printf("headphone detect read failed\r\n");
    }
    dac_set_output(hp == 1 ? DAC_OUT_HEADPHONES : DAC_OUT_SPEAKER);
    init_timer_t(&hp_timer, HP_POLL_MS);
}
