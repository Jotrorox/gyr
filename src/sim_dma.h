#ifndef GYR_SIM_DMA_H
#define GYR_SIM_DMA_H

/* The RP2040's and the RP2350's DMA in the Cortex-M simulator
 * (docs/sim_rp2.md §13): the model cms_dma_ops (kind "dma", sim_dma.c),
 * and the DMA request lines it reads. A PIO block's are sim_pio.h's
 * (cms_pio_dreq, cms_pio_on_dreq); a PL011's are below, in sim_rp2.c: TX
 * while UARTDMACR.TXDMAE is set and the TX FIFO has room, RX while
 * RXDMAE is set and the RX FIFO holds a byte, on the block's `dreq`
 * parameter (TX) and the number after it (RX). */

#include "sim_pio.h"

#include <stdint.h>

/* A PL011's lines now (bit 0 TX, bit 1 RX), and the hook called at
 * cms_now() with the DREQ number whenever one changes (one subscriber). */
uint32_t cms_uart_dreq(struct cms_periph *uart);
void cms_uart_on_dreq(struct cms_periph *uart, cms_dreq_fn fn, void *ctx);

/* DesignWare I2C uses a pair of request lines in the same order. */
uint32_t cms_dw_dreq(struct cms_periph *p);
void cms_dw_on_dreq(struct cms_periph *p, cms_dreq_fn fn, void *ctx);

/* The RP2350's SHA-256 block (sim_accel.c, docs/sim_rp2.md §14): its one
 * line, high while WDATA takes data, on the block's `dreq` parameter. */
uint32_t cms_sha_dreq(struct cms_periph *sha);
void cms_sha_on_dreq(struct cms_periph *sha, cms_dreq_fn fn, void *ctx);
/* The TRNG's sequence starts again from seed (a script's `trng SEED`). */
void cms_trng_seed(struct cms_periph *trng, uint64_t seed);

#endif
