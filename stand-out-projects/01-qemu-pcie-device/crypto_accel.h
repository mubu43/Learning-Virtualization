/* SPDX-License-Identifier: GPL-2.0 */
/*
 * crypto_accel.h - shared register/ABI definitions for the emulated
 * "Crypto Accelerator" PCI device.
 *
 * This header is the single source of truth for the device<->driver contract.
 * The QEMU model (qemu/crypto_accel.c) and the Linux driver
 * (driver/crypto_accel_drv.c) must agree on every constant here.
 */
#ifndef CRYPTO_ACCEL_H
#define CRYPTO_ACCEL_H

/* PCI identity (QEMU-reserved vendor id + our device id). */
#define CRYPTO_VENDOR_ID   0x1234
#define CRYPTO_DEVICE_ID   0xCA01

/* MMIO register offsets (BAR0). */
#define REG_ID             0x00   /* RO: magic 0xCA000001                 */
#define REG_LIVENESS       0x04   /* RW: write X, read ~X (bus check)     */
#define REG_STATUS         0x08   /* RO: bit0 BUSY, bit1 DONE             */
#define REG_CONTROL        0x0C   /* WO: START|IRQ_EN|RESET               */
#define REG_KEY            0x10   /* RW: 8-bit XOR key                    */
#define REG_LENGTH         0x14   /* RW: byte count to process            */
#define REG_IRQ_STATUS     0x18   /* RO: pending vector bitmap            */
#define REG_IRQ_ACK        0x1C   /* WO: write 1 to clear IRQ             */
#define SRAM_OFFSET        0x1000 /* RW: device SRAM data window          */

#define CRYPTO_ID_MAGIC    0xCA000001u
#define CRYPTO_SRAM_SIZE   4096

/* STATUS bits. */
#define ST_BUSY            (1u << 0)
#define ST_DONE            (1u << 1)

/* CONTROL bits. */
#define CTL_START          (1u << 0)
#define CTL_IRQ_EN         (1u << 1)
#define CTL_RESET          (1u << 2)

#endif /* CRYPTO_ACCEL_H */
