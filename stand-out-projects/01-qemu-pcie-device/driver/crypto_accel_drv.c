// SPDX-License-Identifier: GPL-2.0
/*
 * crypto_accel_drv.c - Linux PCI driver for the emulated Crypto Accelerator.
 * ---------------------------------------------------------------------------
 * Stand-out project #1 (guest/driver side). It binds to the QEMU device
 * (vendor 0x1234, device 0xCA01), maps its MMIO BAR, wires up an MSI-X
 * interrupt handler, and exposes a character device /dev/crypto_accel so a
 * user program can submit a buffer + key and get the XOR-transformed result.
 *
 * Concepts demonstrated (the "kernel mode debugging / buses / interrupts"
 * requirement):
 *   - PCI probe/remove and the pci_driver id_table match
 *   - BAR discovery + ioremap (pci_iomap) and readl/writel MMIO accessors
 *   - MSI-X vector allocation (pci_alloc_irq_vectors) + threaded ISR
 *   - a completion to sleep until the device raises "DONE"
 *   - a char-device ioctl/read/write ABI to talk to user space
 *
 * Debug with QEMU's gdb stub + the kernel's kgdb, or just watch dmesg.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/cdev.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/completion.h>
#include <linux/mutex.h>

#include "../crypto_accel.h"

#define DRV_NAME "crypto_accel"

struct crypto_accel_dev {
    struct pci_dev  *pdev;
    void __iomem    *mmio;       /* BAR0 mapping                          */
    int              irq;        /* MSI-X vector                          */
    struct completion done;      /* signalled by the ISR on DONE          */
    struct mutex     io_lock;    /* one request at a time                 */

    /* Char device plumbing. */
    dev_t            devt;
    struct cdev      cdev;
    struct class    *class;
};

/* ------------------------------------------------------------------ */
/* Interrupt handling                                                  */
/* ------------------------------------------------------------------ */

/*
 * The hard ISR: read + ack the device's interrupt status, then wake any
 * waiter. Kept short; heavy work would be pushed to a threaded handler.
 */
static irqreturn_t crypto_accel_isr(int irq, void *data)
{
    struct crypto_accel_dev *d = data;
    u32 irq_status = readl(d->mmio + REG_IRQ_STATUS);

    if (!irq_status)
        return IRQ_NONE;             /* shared line: not ours */

    /* Acknowledge at the device so it deasserts the interrupt. */
    writel(1, d->mmio + REG_IRQ_ACK);

    dev_dbg(&d->pdev->dev, "IRQ: status=0x%x\n", irq_status);
    complete(&d->done);
    return IRQ_HANDLED;
}

/* ------------------------------------------------------------------ */
/* Core operation: program the engine and wait for completion          */
/* ------------------------------------------------------------------ */

static int crypto_accel_run(struct crypto_accel_dev *d,
                            const u8 *buf, size_t len, u8 key)
{
    size_t i;

    if (len > CRYPTO_SRAM_SIZE)
        return -EINVAL;

    mutex_lock(&d->io_lock);

    /* 1. Copy the plaintext into the device SRAM window via MMIO. */
    for (i = 0; i < len; i++)
        writeb(buf[i], d->mmio + SRAM_OFFSET + i);

    /* 2. Program key + length. */
    writel(key, d->mmio + REG_KEY);
    writel(len, d->mmio + REG_LENGTH);

    /* 3. Arm the completion, then start with interrupts enabled. */
    reinit_completion(&d->done);
    writel(CTL_START | CTL_IRQ_EN, d->mmio + REG_CONTROL);

    /* 4. Sleep until the ISR fires (or time out to survive a wedged device). */
    if (!wait_for_completion_timeout(&d->done, msecs_to_jiffies(1000))) {
        dev_err(&d->pdev->dev, "engine timeout\n");
        mutex_unlock(&d->io_lock);
        return -ETIMEDOUT;
    }

    mutex_unlock(&d->io_lock);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Char device: write(plaintext) then read(ciphertext). Key via llseek */
/* is avoided; we keep it simple: the first byte written is the key.   */
/* ------------------------------------------------------------------ */

static struct crypto_accel_dev *file_to_dev(struct file *f)
{
    return container_of(f->f_inode->i_cdev, struct crypto_accel_dev, cdev);
}

static ssize_t crypto_accel_write(struct file *f, const char __user *ubuf,
                                  size_t len, loff_t *off)
{
    struct crypto_accel_dev *d = file_to_dev(f);
    u8 *kbuf;
    u8 key;
    int ret;

    /* Wire format: [1 byte key][payload...]. */
    if (len < 2 || len > CRYPTO_SRAM_SIZE + 1)
        return -EINVAL;

    kbuf = kmalloc(len, GFP_KERNEL);
    if (!kbuf)
        return -ENOMEM;
    if (copy_from_user(kbuf, ubuf, len)) {
        kfree(kbuf);
        return -EFAULT;
    }

    key = kbuf[0];
    ret = crypto_accel_run(d, kbuf + 1, len - 1, key);
    kfree(kbuf);
    return ret ? ret : (ssize_t)len;
}

static ssize_t crypto_accel_read(struct file *f, char __user *ubuf,
                                 size_t len, loff_t *off)
{
    struct crypto_accel_dev *d = file_to_dev(f);
    size_t i;

    if (*off >= CRYPTO_SRAM_SIZE)
        return 0;
    if (len > CRYPTO_SRAM_SIZE - *off)
        len = CRYPTO_SRAM_SIZE - *off;

    /* Stream the transformed SRAM back to user space, byte by byte. */
    for (i = 0; i < len; i++) {
        u8 b = readb(d->mmio + SRAM_OFFSET + *off + i);
        if (put_user(b, ubuf + i))
            return -EFAULT;
    }
    *off += len;
    return len;
}

static const struct file_operations crypto_accel_fops = {
    .owner = THIS_MODULE,
    .write = crypto_accel_write,
    .read  = crypto_accel_read,
    .llseek = default_llseek,
};

/* ------------------------------------------------------------------ */
/* PCI probe / remove                                                  */
/* ------------------------------------------------------------------ */

static int crypto_accel_probe(struct pci_dev *pdev,
                              const struct pci_device_id *id)
{
    struct crypto_accel_dev *d;
    u32 magic;
    int ret;

    d = devm_kzalloc(&pdev->dev, sizeof(*d), GFP_KERNEL);
    if (!d)
        return -ENOMEM;
    d->pdev = pdev;
    init_completion(&d->done);
    mutex_init(&d->io_lock);
    pci_set_drvdata(pdev, d);

    /* 1. Enable the device (turns on its memory + bus-master decoding). */
    ret = pci_enable_device(pdev);
    if (ret)
        return ret;
    pci_set_master(pdev);

    /* 2. Reserve and map BAR0. */
    ret = pci_request_region(pdev, 0, DRV_NAME);
    if (ret)
        goto err_disable;
    d->mmio = pci_iomap(pdev, 0, 0);
    if (!d->mmio) {
        ret = -ENOMEM;
        goto err_release;
    }

    /* 3. Sanity-check we bound to the right hardware. */
    magic = readl(d->mmio + REG_ID);
    if (magic != CRYPTO_ID_MAGIC) {
        dev_err(&pdev->dev, "bad ID 0x%x (expected 0x%x)\n",
                magic, CRYPTO_ID_MAGIC);
        ret = -ENODEV;
        goto err_unmap;
    }
    /* Bus liveness check: write, read back complement. */
    writel(0xA5A5A5A5, d->mmio + REG_LIVENESS);
    if (readl(d->mmio + REG_LIVENESS) != (u32)~0xA5A5A5A5) {
        dev_err(&pdev->dev, "liveness check failed\n");
        ret = -EIO;
        goto err_unmap;
    }

    /* 4. Allocate one MSI-X vector and request a threaded IRQ. */
    ret = pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_MSIX);
    if (ret < 0) {
        dev_warn(&pdev->dev, "MSI-X unavailable, falling back to INTx\n");
        ret = pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_LEGACY);
        if (ret < 0)
            goto err_unmap;
    }
    d->irq = pci_irq_vector(pdev, 0);
    ret = request_irq(d->irq, crypto_accel_isr, IRQF_SHARED, DRV_NAME, d);
    if (ret)
        goto err_free_vectors;

    /* 5. Create /dev/crypto_accel. */
    ret = alloc_chrdev_region(&d->devt, 0, 1, DRV_NAME);
    if (ret)
        goto err_free_irq;
    cdev_init(&d->cdev, &crypto_accel_fops);
    d->cdev.owner = THIS_MODULE;
    ret = cdev_add(&d->cdev, d->devt, 1);
    if (ret)
        goto err_unregister;
    d->class = class_create(DRV_NAME);
    if (IS_ERR(d->class)) {
        ret = PTR_ERR(d->class);
        goto err_cdev;
    }
    device_create(d->class, &pdev->dev, d->devt, NULL, DRV_NAME);

    dev_info(&pdev->dev, "crypto_accel bound: BAR0=%p irq=%d /dev/%s\n",
             d->mmio, d->irq, DRV_NAME);
    return 0;

err_cdev:
    cdev_del(&d->cdev);
err_unregister:
    unregister_chrdev_region(d->devt, 1);
err_free_irq:
    free_irq(d->irq, d);
err_free_vectors:
    pci_free_irq_vectors(pdev);
err_unmap:
    pci_iounmap(pdev, d->mmio);
err_release:
    pci_release_region(pdev, 0);
err_disable:
    pci_disable_device(pdev);
    return ret;
}

static void crypto_accel_remove(struct pci_dev *pdev)
{
    struct crypto_accel_dev *d = pci_get_drvdata(pdev);

    device_destroy(d->class, d->devt);
    class_destroy(d->class);
    cdev_del(&d->cdev);
    unregister_chrdev_region(d->devt, 1);

    free_irq(d->irq, d);
    pci_free_irq_vectors(pdev);
    pci_iounmap(pdev, d->mmio);
    pci_release_region(pdev, 0);
    pci_disable_device(pdev);
    dev_info(&pdev->dev, "crypto_accel removed\n");
}

static const struct pci_device_id crypto_accel_ids[] = {
    { PCI_DEVICE(CRYPTO_VENDOR_ID, CRYPTO_DEVICE_ID) },
    { 0, }
};
MODULE_DEVICE_TABLE(pci, crypto_accel_ids);

static struct pci_driver crypto_accel_driver = {
    .name     = DRV_NAME,
    .id_table = crypto_accel_ids,
    .probe    = crypto_accel_probe,
    .remove   = crypto_accel_remove,
};
module_pci_driver(crypto_accel_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Virtualization Ramp-up");
MODULE_DESCRIPTION("PCI driver for the emulated QEMU crypto-accel device");
MODULE_VERSION("1.0");
