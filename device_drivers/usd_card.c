#include "usd_card.h"
#include "peripherals/spi.h"
#include "peripherals/systick.h"

#include "peripherals/dma.h"

/* NOTE: Debugging */
#include <stdio.h>

#define BIT(x)  (1U << (x))
#define NOARGS  (0)
#define NOCRC   (0)
#define CHECK_PATTERN   (0xAA)
#define SECTOR_SIZE (512)
#define DATA_START_TOKEN    ((uint8_t) 0xFC)
#define STOP_TRANS_TOKEN    ((uint8_t) 0xFD)
#define DAT_RES_SUCCESS     ((uint8_t) 0x05)

/* NOTE: See SD Card Physical Layer Simplified Specification */

/* SPI mode Command, Response, and Data Token formats */
typedef struct command {
    uint8_t arr[6];
} cmd_t;

typedef struct response1 {
    uint8_t arr[1];
} r1_t;

typedef struct response2 {
    uint8_t arr[2];
} r2_t;

typedef struct response3 {
    uint8_t arr[5];
} r3_t;

typedef struct response7 {
    uint8_t arr[5];
} r7_t;

/*  Helper functions.
    NOTE: the send/receive bytes don't stall until a non-0xFF byte
        is encountered. Meaning it will accept any byte including 0xFF.

        A timeout mechanism for these SPI-facing functions would be nice,
        so that we don't block our CPU in the event something stalls.
 */
static void set_cmd(cmd_t *cmd, uint8_t cmdno, uint32_t args, uint8_t crc7);
static void send_cmd(cmd_t *cmd);
static void send_byte(uint8_t byte);
static void receive_r1(r1_t *response);
static void receive_r2(r2_t *response);
static void receive_r7(r7_t *response);
static void receive_byte(r1_t *response);

static void     sd_card_power_on(void);
static uint8_t  sd_card_enter_spi(void);
static uint8_t  sd_card_spi_initialize(void);

static inline void set_cmd(cmd_t *cmd, uint8_t cmdno, uint32_t args,
    uint8_t crc7) {
    uint8_t *ptr = cmd->arr;
    cmdno &= 0b111111;  /* Mask excess bits */
    crc7 &= 0b1111111;
    *ptr++ = (uint8_t) ((0b01 << 6U) | cmdno);  /* Set command index */
    for (int i = 3; i >= 0; i--) {              /* Set arguments */
        *ptr++ = (uint8_t) (args >> (i * 8));
    }
    *ptr = (uint8_t) ((crc7 << 1U) | 1U);       /* Set CRC */
}

static inline void send_cmd(cmd_t *cmd) {
    uint8_t *ptr = cmd->arr;
    for(int i = 0; i < 6; i++, ptr++) {
        spi_transfer(*ptr);
        #ifdef DEV_ENV
        printf("CMD Byte %d: %x\r\n", i, *ptr);
        #endif
    }
}

static inline void send_byte(uint8_t byte) {
    spi_transfer(byte);
    #ifdef DEV_ENV
    printf("Byte Sent: %x\r\n", byte);
    #endif    
}

static inline void receive_r1(r1_t *response) {
    while ((response->arr[0] = spi_transfer((uint8_t) 0xFF)) == 0xFF) {
        (void) 0;
    }
    #ifdef DEV_ENV
    printf("R1 Byte 0: %x\r\n", response->arr[0]);
    #endif
}

static inline void receive_r2(r2_t *response) {
    while ((response->arr[0] = spi_transfer((uint8_t) 0xFF)) == 0xFF) {
        (void) 0;
    }
    response->arr[1] = spi_transfer((uint8_t) 0xFF);
    #ifdef DEV_ENV
    for (int i = 0; i < 2; i++) {
        printf("R2 Byte %d: %x\r\n", i, response->arr[i]);
    }
    #endif
}

static inline void receive_r7(r7_t *response) {
    while ((response->arr[0] = spi_transfer((uint8_t) 0xFF)) == 0xFF) {
        (void) 0;
    }
    for (int i = 1; i < 5; i++) {
        response->arr[i] = spi_transfer((uint8_t) 0xFF);
    }
    #ifdef DEV_ENV
    for (int i = 0; i < 5; i++) {
        printf("R7 Byte %d: %x\r\n", i, response->arr[i]);
    }
    #endif
}

static inline void receive_byte(r1_t *response) {
    response->arr[0] = spi_transfer((uint8_t) 0xFF);
    #ifdef DEV_ENV
    printf("Byte Received: %x\r\n", response->arr[0]);
    #endif
}

/*  Delay for atleast 1ms for voltage in SPI module to ramp up to 3.3V.
    Set MOSI and CS high for atleast 74 cycles at 100-400KHz. */
static void sd_card_power_on() { 
    delay(3);
    
    SPI2->CR1 &= ~(0b111U << 3U);
    SPI2->CR1 |= 0b101U << 3U;   /* fpclk/64 ~ 250KHz, which is safe for SD */
    /* baud rate handled in spi init function*/

    SPI2->CR1 |= BIT(8);    
    SPI2->CR1 |= BIT(9);                // CS High
 
    SPI2->CR1 |= BIT(6);

    for (int i = 0; i < 10; i++) {
        spi_transfer((uint8_t) 0xFF);   // MOSI High
    }
    SPI2->CR1 &= ~(BIT(9)); // Reset SSM to allow HW control of CS pin.
 
    SPI2->CR1 &= ~BIT(6);

    printf("SD card has finished powering on!\r\n");
}

/* Issues CMD0 and CS low, which resets the SD card into SPI mode. */
static uint8_t sd_card_enter_spi() {
    cmd_t CMD = {0};
    r1_t RES1 = {0};
    uint8_t attempt = 0;

    /* CMD0: RESET */
    set_cmd(&CMD, 0, NOARGS, 0b1001010);
 
    SPI2->CR1 |= BIT(6);

    resend:
    send_cmd(&CMD);

    delay(100);

    receive_r1(&RES1);

    /* Expecting 0x01 (idle bit set) as as response. */
    if (RES1.arr[0] != 0x01) {  
        if (attempt++ < 10) {
            goto resend;
        }
        else {
            printf("SD card failed to enter SPI. Aborting...\r\n");
            return FAIL;
        }
    }

    SPI2->CR1 &= ~BIT(6);
    
    printf("SD card entered SPI mode!\r\n");
    return SUCCESS;
}

/* Transition from SPI idle mode to SPI data transfer mode. */
static uint8_t sd_card_spi_initialize(void) {
    cmd_t CMD = {0};
    r1_t RES1 = {0};
    r7_t RES7 = {0};
    uint8_t attempt = 0;
 
    /*  Send CMD8 w/ VHS set to 3.3V range and 0xAA check pattern */
    set_cmd(&CMD, 8, BIT(8) | CHECK_PATTERN, NOCRC);
 
    SPI2->CR1 |= BIT(6);

    resend_cmd8:
    send_cmd(&CMD);
    receive_r7(&RES7);
    /*  Expected Response:
        1st byte 0x1 to indicate idle state.
        4th byte last 4 bits 0b0001 to indicate 3.3V support.
        5th byte echo of check pattern. */
    if ((RES7.arr[0] != 0x1) ||
        (RES7.arr[3] & 15U) != 0x1 ||
        (RES7.arr[4] != CHECK_PATTERN)) {
        if (attempt < 3) {
            goto resend_cmd8;
        }
        else {
            printf("SD card failed CMD8 response check. Aborting...\r\n");
            return FAIL;
        }
    }

    /*  Send CMD55 to indicate next command is an APPCMD.
        Send ACMD41 with HCS set to 1 (our SD card is 4GB SDHC)
        Receive R1 response, and wait for idle bit to clear.
        Card identification mode is optional */
    attempt = 0;
    resend_acmd41:
    set_cmd(&CMD, 55, NOARGS, NOCRC);
    send_cmd(&CMD);
    receive_r1(&RES1); 
    
    set_cmd(&CMD, 41, (1U << 30U), NOCRC);
    send_cmd(&CMD);
    delay(100);
    receive_r1(&RES1);

    if (RES1.arr[0] != 0x0) {
        if (attempt++ < 3) {
            goto resend_acmd41;
        } 
        else {
            printf("ACMD41 failed to initialize SD card\r\n");
            return FAIL;
        }
    }
 
    SPI2->CR1 &= ~BIT(6);

    printf("SD card entered SPI data transfer mode!\r\n");
    return SUCCESS;
}

/* Public-facing microSD card API: usd_card.h */
uint8_t sd_card_init() {
    sd_card_power_on();
    if (sd_card_enter_spi() == FAIL) { return FAIL; } 
    if (sd_card_spi_initialize() == FAIL) { return FAIL; }
    /* crank up spi frequency: 8MHz on clear */
    SPI2->CR1 &= ~(0b111U << 3U);
    SPI2->CR1 |= (0b001U << 3U);    /* 10 MHz limit? */
    return SUCCESS;
};

uint8_t sd_card_get_status(void) {
    cmd_t CMD = {0};
    r2_t RES2 = {0};

    SPI2->CR1 |= BIT(6);

    /* CMD13: SEND_STATUS */
    set_cmd(&CMD, 13, NOARGS, NOCRC);
    send_cmd(&CMD);
    receive_r2(&RES2);
    if (RES2.arr[0] != 0 || RES2.arr[1] != 0) {
        printf("SD card status has an error bit set\r\n");
        return FAIL;
    }
    #ifdef DEV_ENV
    printf("SD card status good\r\n");
    #endif

    SPI2->CR1 &= ~BIT(6);
    
    return SUCCESS;
}

/* NOTE: To myself, I did consider trying to use DMA somewhere in here,
    but due to how tightly-coupled our tasks are (display and audio playback
    depend on the sd card reads) and the importance of the sequential order
    of our tasks, there doesn't seem to be much benefit to using DMA here. 

    Like, what else could the CPU be doing while waiting for MP3 chunks
    from storage? Not much else to be honest, one could argue the CPU
    could be handling user inputs in the meanwhile, but that rarely happens
    so its wasted CPU cycles, and the user-input handling probably won't
    slow down audio playback too much. In the media-player state, button
    inputs would either be intended to 1) pause/play, 2) volume control, 3)
    transition back into filesystem navigation, 4) seeking. 3 of these options
    involve interrupting audio playback, which is okay. For volume control, 
    audio playback shouldn't be noticably interrupted, and it involves
    setting a volume control register via i2c with the DAC. */
/* ---------------------------------------------------------------------- */
/* Bounded waits for the data-transfer path. Every wait gives up after a  */
/* timeout instead of spinning forever on a stuck or removed card.        */
/* ---------------------------------------------------------------------- */

#define TIMEOUT_READY_MS    (500U)  /* busy after a write: spec max 250ms */
#define TIMEOUT_TOKEN_MS    (200U)  /* read data token: spec max 100ms */
#define NCR_MAX_BYTES       (10U)   /* command response within 8 bytes */
#define DATA_TOKEN          ((uint8_t) 0xFE)

static inline void spi_on(void)  { SPI2->CR1 |= BIT(6); }   /* CS low */
static inline void spi_off(void) { SPI2->CR1 &= ~BIT(6); }  /* CS high */

/* Clock until the card stops signalling busy (returns 0xFF). */
static uint8_t wait_ready(uint32_t timeout_ms) {
    uint32_t t0 = get_s_ticks();
    do {
        if (spi_transfer((uint8_t) 0xFF) == 0xFF) {
            return SUCCESS;
        }
    } while (get_s_ticks() - t0 < timeout_ms);
    return FAIL;
}

/* Send a command and return its R1 byte (0xFF if no response). */
static uint8_t command_r1(uint8_t cmdno, uint32_t arg) {
    cmd_t CMD = {0};
    uint8_t r1 = 0xFF;
    set_cmd(&CMD, cmdno, arg, NOCRC);
    send_cmd(&CMD);
    for (uint32_t i = 0; i < NCR_MAX_BYTES; i++) {
        r1 = spi_transfer((uint8_t) 0xFF);
        if (!(r1 & 0x80U)) {
            break;  /* valid R1 has bit 7 clear */
        }
    }
    return r1;
}

/* Wait for the first non-0xFF byte (a data token) and return it. */
static uint8_t wait_token(uint32_t timeout_ms) {
    uint32_t t0 = get_s_ticks();
    uint8_t b;
    do {
        b = spi_transfer((uint8_t) 0xFF);
        if (b != 0xFF) {
            return b;
        }
    } while (get_s_ticks() - t0 < timeout_ms);
    return 0xFF;
}

uint8_t sd_card_multi_read(uint32_t LBA, uint8_t *srcbuf, uint32_t sec_cnt) {
    uint8_t res = SUCCESS;

    spi_on();
    if (wait_ready(TIMEOUT_READY_MS) != SUCCESS) {
        printf("SD read: card busy\r\n");
        spi_off();
        return FAIL;
    }

    /* CMD18: READ_MULTIPLE_BLOCK */
    uint8_t r1 = command_r1(18, LBA);
    if (r1 != 0x00) {
        printf("SD read: CMD18 R1 %x\r\n", r1);
        spi_off();
        return FAIL;
    }

    while (sec_cnt-- > 0) {
        /* Expect the data start token before each block. */
        uint8_t tok = wait_token(TIMEOUT_TOKEN_MS);
        if (tok != DATA_TOKEN) {
            printf("SD read: bad data token %x\r\n", tok);
            res = FAIL;
            break;
        }
        spi_block_transfer_read(srcbuf);
        srcbuf += SECTOR_SIZE;
        spi_transfer((uint8_t) 0xFF);   /* 16-bit CRC, ignored */
        spi_transfer((uint8_t) 0xFF);
    }

    /* CMD12: STOP_TRANSMISSION, also after an error. The card answers with
        a stuff byte (possibly leftover data, so it can look like a valid
        R1) before the real R1: skip it, poll the R1, then wait for busy. */
    cmd_t stop = {0};
    set_cmd(&stop, 12, NOARGS, NOCRC);
    send_cmd(&stop);
    spi_transfer((uint8_t) 0xFF);   /* stuff byte */
    for (uint32_t i = 0; i < NCR_MAX_BYTES; i++) {
        if (!(spi_transfer((uint8_t) 0xFF) & 0x80U)) {
            break;  /* R1 */
        }
    }
    if (wait_ready(TIMEOUT_READY_MS) != SUCCESS) {
        res = FAIL;
    }

    spi_off();
    return res;
}

/* Multi-block write (CMD25). Fixed for step 2 of the playlist work; it had
    never run before, since nothing wrote to the card:
    - SPI was never enabled (every read disables it when done), so the first
      write would spin forever waiting for RXNE with the card deselected.
    - The 2 CRC bytes after each data block weren't sent (it only worked by
      accident, because the response poll clocks out 0xFF bytes).
    - No timeouts on the response/busy waits.
    - It didn't wait for the card to be ready before the command. */
uint8_t sd_card_multi_write(uint32_t LBA, const uint8_t *databuf,
                             uint32_t sec_cnt) {
    uint8_t res = SUCCESS;

    spi_on();
    if (wait_ready(TIMEOUT_READY_MS) != SUCCESS) {
        printf("SD write: card busy\r\n");
        spi_off();
        return FAIL;
    }

    /* CMD25: WRITE_MULTIPLE_BLOCK */
    uint8_t r1 = command_r1(25, LBA);
    if (r1 != 0x00) {
        printf("SD write: CMD25 R1 %x\r\n", r1);
        spi_off();
        return FAIL;
    }
    spi_transfer((uint8_t) 0xFF);   /* at least one byte gap before data */

    while (sec_cnt-- > 0) {
        send_byte(DATA_START_TOKEN);
        for (uint32_t i = 0; i < SECTOR_SIZE; i++) {
            send_byte(*databuf++);
        }
        spi_transfer((uint8_t) 0xFF);   /* 16-bit CRC (not checked in SPI */
        spi_transfer((uint8_t) 0xFF);   /* mode, but must be sent)        */

        /* Data response token: xxx0sss1, sss = 010 accepted. */
        uint8_t resp = wait_token(TIMEOUT_TOKEN_MS);
        if ((resp & 0x1FU) != DAT_RES_SUCCESS) {
            printf("SD write: data response %x\r\n", resp);
            res = FAIL;
            break;
        }
        /* Card is busy (holds MISO low) while it programs the block. */
        if (wait_ready(TIMEOUT_READY_MS) != SUCCESS) {
            printf("SD write: busy timeout\r\n");
            res = FAIL;
            break;
        }
    }

    /* Stop Tran token ends a CMD25 transfer, also after an error. */
    send_byte(STOP_TRANS_TOKEN);
    spi_transfer((uint8_t) 0xFF);   /* stuff byte before busy */
    if (wait_ready(TIMEOUT_READY_MS) != SUCCESS) {
        printf("SD write: busy timeout after stop\r\n");
        res = FAIL;
    }

    spi_off();
    return res;
}
