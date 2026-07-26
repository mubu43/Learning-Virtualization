/*
 * crypto_accel.c - a custom emulated PCI device for QEMU: "Crypto Accelerator".
 * ---------------------------------------------------------------------------
 * Stand-out project #1 (QEMU side). This models a fictional PCIe crypto engine
 * that a guest driver can program to XOR-encrypt a buffer in "device memory".
 * It is deliberately modeled after QEMU's educational `hw/misc/edu.c` device
 * so it slots into a real QEMU tree with minimal friction.
 *
 * What the device exposes to the guest:
 *   - a PCI config space (vendor/device ID, one MMIO BAR, MSI-X capability)
 *   - a bank of MMIO registers (see the register map below)
 *   - a small internal SRAM buffer the guest DMAs data into/out of
 *   - an asynchronous "engine" that runs on a worker thread and, when done,
 *     raises an MSI-X interrupt back to the guest
 *
 * Pair this with the Linux kernel driver in ../driver/crypto_accel_drv.c.
 *
 * ------------------------- MMIO REGISTER MAP -------------------------------
 *  Offset  Name          Access  Meaning
 *  0x00    ID            RO      Magic identifier 0xCA000001
 *  0x04    LIVENESS      RW      Write X -> read back ~X (bus sanity check)
 *  0x08    STATUS        RO      bit0 = BUSY, bit1 = DONE
 *  0x0C    CONTROL       WO      bit0 = START, bit1 = IRQ_ENABLE, bit2 = RESET
 *  0x10    KEY           RW      8-bit XOR key (low byte used)
 *  0x14    LENGTH        RW      number of bytes to process (<= SRAM size)
 *  0x18    IRQ_STATUS    RO      pending interrupt vector bitmap
 *  0x1C    IRQ_ACK       WO      write 1 to clear the interrupt
 *  0x1000+ SRAM window   RW      data buffer (device-internal SRAM)
 * ---------------------------------------------------------------------------
 *
 * NOTE: This file uses the QEMU device-model API and only compiles INSIDE a
 * QEMU source tree (added to hw/misc/ with a meson.build entry). It is not a
 * standalone program. See README.md for integration steps.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "hw/pci/pci.h"
#include "hw/pci/msi.h"
#include "hw/hw.h"
#include "qemu/module.h"
#include "qemu/thread.h"
#include "qapi/error.h"
#include "qom/object.h"

#define TYPE_CRYPTO_ACCEL "crypto-accel"
typedef struct CryptoAccelState CryptoAccelState;
DECLARE_INSTANCE_CHECKER(CryptoAccelState, CRYPTO_ACCEL, TYPE_CRYPTO_ACCEL)

/* Register offsets (see map above). */
enum {
    REG_ID          = 0x00,
    REG_LIVENESS    = 0x04,
    REG_STATUS      = 0x08,
    REG_CONTROL     = 0x0C,
    REG_KEY         = 0x10,
    REG_LENGTH      = 0x14,
    REG_IRQ_STATUS  = 0x18,
    REG_IRQ_ACK     = 0x1C,
    SRAM_OFFSET     = 0x1000,
};

/* STATUS bits */
#define ST_BUSY     (1u << 0)
#define ST_DONE     (1u << 1)
/* CONTROL bits */
#define CTL_START   (1u << 0)
#define CTL_IRQ_EN  (1u << 1)
#define CTL_RESET   (1u << 2)

#define CRYPTO_ID_MAGIC 0xCA000001u
#define SRAM_SIZE       (4 * KiB)
#define MMIO_SIZE       (8 * KiB)   /* registers + SRAM window */
#define NUM_MSIX_VEC    1

struct CryptoAccelState {
    PCIDevice pdev;
    MemoryRegion mmio;

    /* Register file. */
    uint32_t liveness;
    uint32_t status;
    uint32_t key;
    uint32_t length;
    uint32_t irq_status;

    /* Device-internal SRAM the guest fills, the engine transforms. */
    uint8_t  sram[SRAM_SIZE];

    /* Worker thread that emulates asynchronous engine latency. */
    QemuThread thread;
    QemuMutex  lock;
    QemuCond   cond;
    bool       stopping;
    bool       work_pending;
    bool       irq_enabled;
};

/* Raise an MSI-X interrupt (falls back to legacy INTx if MSI-X is off). */
static void crypto_raise_irq(CryptoAccelState *s, uint32_t vec_bit)
{
    s->irq_status |= vec_bit;
    if (msix_enabled(&s->pdev)) {
        msix_notify(&s->pdev, 0);
    } else {
        pci_set_irq(&s->pdev, 1);
    }
}

static void crypto_lower_irq(CryptoAccelState *s)
{
    s->irq_status = 0;
    if (!msix_enabled(&s->pdev)) {
        pci_set_irq(&s->pdev, 0);
    }
}

/*
 * The engine: XOR every byte of the SRAM (up to `length`) with `key`.
 * Runs on a worker thread to model real hardware latency and to exercise the
 * guest driver's interrupt path (rather than completing synchronously).
 */
static void *crypto_engine_thread(void *opaque)
{
    CryptoAccelState *s = opaque;

    qemu_mutex_lock(&s->lock);
    while (!s->stopping) {
        if (!s->work_pending) {
            qemu_cond_wait(&s->cond, &s->lock);
            continue;
        }
        s->work_pending = false;

        uint32_t len = s->length;
        uint8_t  k   = s->key & 0xFF;
        if (len > SRAM_SIZE) {
            len = SRAM_SIZE;
        }

        /* Do the transform (drop the lock so MMIO isn't blocked). */
        qemu_mutex_unlock(&s->lock);
        for (uint32_t i = 0; i < len; i++) {
            s->sram[i] ^= k;
        }
        qemu_mutex_lock(&s->lock);

        /* Completion: update status and interrupt the guest. */
        s->status &= ~ST_BUSY;
        s->status |= ST_DONE;
        if (s->irq_enabled) {
            crypto_raise_irq(s, 0x1);
        }
    }
    qemu_mutex_unlock(&s->lock);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* MMIO read/write dispatch                                            */
/* ------------------------------------------------------------------ */

static uint64_t crypto_mmio_read(void *opaque, hwaddr addr, unsigned size)
{
    CryptoAccelState *s = opaque;

    /* SRAM window. */
    if (addr >= SRAM_OFFSET && addr < SRAM_OFFSET + SRAM_SIZE) {
        uint64_t off = addr - SRAM_OFFSET;
        uint64_t val = 0;
        memcpy(&val, &s->sram[off], size <= 8 ? size : 8);
        return val;
    }

    switch (addr) {
    case REG_ID:         return CRYPTO_ID_MAGIC;
    case REG_LIVENESS:   return s->liveness;
    case REG_STATUS:     return s->status;
    case REG_KEY:        return s->key;
    case REG_LENGTH:     return s->length;
    case REG_IRQ_STATUS: return s->irq_status;
    default:
        return 0;
    }
}

static void crypto_mmio_write(void *opaque, hwaddr addr,
                              uint64_t val, unsigned size)
{
    CryptoAccelState *s = opaque;

    /* SRAM window. */
    if (addr >= SRAM_OFFSET && addr < SRAM_OFFSET + SRAM_SIZE) {
        uint64_t off = addr - SRAM_OFFSET;
        memcpy(&s->sram[off], &val, size <= 8 ? size : 8);
        return;
    }

    switch (addr) {
    case REG_LIVENESS:
        /* Classic "does the bus work?" register: read back the complement. */
        s->liveness = ~(uint32_t)val;
        break;
    case REG_KEY:
        s->key = val & 0xFF;
        break;
    case REG_LENGTH:
        s->length = val;
        break;
    case REG_CONTROL:
        if (val & CTL_RESET) {
            s->status = 0;
            s->length = 0;
            s->key = 0;
            crypto_lower_irq(s);
        }
        if (val & CTL_IRQ_EN) {
            s->irq_enabled = true;
        }
        if (val & CTL_START) {
            qemu_mutex_lock(&s->lock);
            s->status = ST_BUSY;
            s->irq_enabled = !!(val & CTL_IRQ_EN);
            s->work_pending = true;
            qemu_cond_signal(&s->cond);
            qemu_mutex_unlock(&s->lock);
        }
        break;
    case REG_IRQ_ACK:
        if (val & 0x1) {
            crypto_lower_irq(s);
            s->status &= ~ST_DONE;
        }
        break;
    default:
        break;
    }
}

static const MemoryRegionOps crypto_mmio_ops = {
    .read       = crypto_mmio_read,
    .write      = crypto_mmio_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 8 },
    .impl  = { .min_access_size = 4, .max_access_size = 8 },
};

/* ------------------------------------------------------------------ */
/* QEMU device lifecycle                                               */
/* ------------------------------------------------------------------ */

static void crypto_accel_realize(PCIDevice *pdev, Error **errp)
{
    CryptoAccelState *s = CRYPTO_ACCEL(pdev);
    uint8_t *pci_conf = pdev->config;

    /* Enable INTx line (used as MSI-X fallback). */
    pci_config_set_interrupt_pin(pci_conf, 1);

    qemu_mutex_init(&s->lock);
    qemu_cond_init(&s->cond);

    /* BAR0: the MMIO register + SRAM window. */
    memory_region_init_io(&s->mmio, OBJECT(s), &crypto_mmio_ops, s,
                          "crypto-accel-mmio", MMIO_SIZE);
    pci_register_bar(pdev, 0, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->mmio);

    /* Advertise one MSI-X vector (BAR0 hosts the table + PBA for simplicity). */
    if (msix_init_exclusive_bar(pdev, NUM_MSIX_VEC, 0, errp)) {
        return;
    }
    msix_vector_use(pdev, 0);

    /* Spin up the engine worker. */
    s->stopping = false;
    qemu_thread_create(&s->thread, "crypto-accel-engine",
                       crypto_engine_thread, s, QEMU_THREAD_JOINABLE);
}

static void crypto_accel_exit(PCIDevice *pdev)
{
    CryptoAccelState *s = CRYPTO_ACCEL(pdev);

    qemu_mutex_lock(&s->lock);
    s->stopping = true;
    qemu_cond_signal(&s->cond);
    qemu_mutex_unlock(&s->lock);
    qemu_thread_join(&s->thread);

    msix_uninit_exclusive_bar(pdev);
    qemu_cond_destroy(&s->cond);
    qemu_mutex_destroy(&s->lock);
}

static void crypto_accel_class_init(ObjectClass *class, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(class);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(class);

    k->realize   = crypto_accel_realize;
    k->exit      = crypto_accel_exit;
    /* A QEMU-reserved vendor id + our own device id. */
    k->vendor_id = PCI_VENDOR_ID_QEMU;   /* 0x1234 */
    k->device_id = 0xCA01;
    k->revision  = 0x01;
    k->class_id  = PCI_CLASS_OTHERS;

    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
}

static void crypto_accel_register_types(void)
{
    static const InterfaceInfo interfaces[] = {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    };
    static const TypeInfo crypto_accel_info = {
        .name          = TYPE_CRYPTO_ACCEL,
        .parent        = TYPE_PCI_DEVICE,
        .instance_size = sizeof(CryptoAccelState),
        .class_init    = crypto_accel_class_init,
        .interfaces    = interfaces,
    };
    type_register_static(&crypto_accel_info);
}
type_init(crypto_accel_register_types)
