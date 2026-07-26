// SPDX-License-Identifier: GPL-2.0
/*
 * ringbuf_dev - a virtual character device backed by a kernel ring buffer.
 * ---------------------------------------------------------------------------
 * Stage 2 of the virtualization ramp-up: dropping into kernel space.
 *
 * This module creates /dev/ringbuf. User space can:
 *   - write()  bytes into a fixed-size, kernel-resident circular buffer.
 *   - read()   bytes back out in FIFO order (a classic producer/consumer).
 *
 * It demonstrates the kernel-mode idioms a hypervisor/driver engineer needs:
 *   - character device registration (alloc_chrdev_region + cdev)
 *   - the file_operations dispatch table
 *   - copy_to_user / copy_from_user (never dereference user pointers!)
 *   - a hand-rolled circular buffer (so the mechanics are visible)
 *   - concurrency control with a mutex + wait queues (blocking I/O)
 *   - poll()/select() support so the device plays well with event loops
 *
 * See README.md for the full architectural walkthrough and the GDB-over-QEMU
 * debugging recipe.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/sched.h>
#include <linux/poll.h>
#include <linux/errno.h>

#define DEVICE_NAME   "ringbuf"
#define CLASS_NAME    "ringbuf_class"
#define RB_CAPACITY   4096            /* bytes; power of two keeps math simple */

/* ------------------------------------------------------------------ */
/* Module parameters                                                   */
/* ------------------------------------------------------------------ */
static int capacity = RB_CAPACITY;
module_param(capacity, int, 0444);
MODULE_PARM_DESC(capacity, "Ring buffer capacity in bytes (default 4096)");

/* ------------------------------------------------------------------ */
/* Device state                                                        */
/* ------------------------------------------------------------------ */

/*
 * A simple byte-oriented circular buffer.
 *   head - index where the next byte will be WRITTEN (producer)
 *   tail - index where the next byte will be READ    (consumer)
 * We keep `count` explicit so we can distinguish "full" from "empty"
 * without sacrificing a slot. All fields are protected by `lock`.
 */
struct ring_buffer {
    char           *data;
    size_t          capacity;
    size_t          head;
    size_t          tail;
    size_t          count;      /* number of valid bytes currently stored */
    struct mutex    lock;
    wait_queue_head_t read_wq;  /* readers block here when empty  */
    wait_queue_head_t write_wq; /* writers block here when full   */
};

static struct ring_buffer rb;

/* Character-device plumbing. */
static dev_t          dev_number;   /* major+minor, allocated dynamically */
static struct cdev    ringbuf_cdev;
static struct class  *ringbuf_class;
static struct device *ringbuf_device;

/* ------------------------------------------------------------------ */
/* Ring-buffer primitives (caller must hold rb.lock)                   */
/* ------------------------------------------------------------------ */

static inline size_t rb_free_space(const struct ring_buffer *r)
{
    return r->capacity - r->count;
}

/* Copy up to `len` bytes FROM user space INTO the ring. Returns bytes moved. */
static ssize_t rb_write_from_user(struct ring_buffer *r,
                                  const char __user *ubuf, size_t len)
{
    size_t to_write = min(len, rb_free_space(r));
    size_t written = 0;

    while (written < to_write) {
        /* Contiguous run from head to end-of-buffer (handles wrap-around). */
        size_t chunk = min(to_write - written, r->capacity - r->head);
        if (copy_from_user(r->data + r->head, ubuf + written, chunk))
            return -EFAULT;
        r->head = (r->head + chunk) % r->capacity;
        written += chunk;
    }
    r->count += written;
    return written;
}

/* Copy up to `len` bytes FROM the ring INTO user space. Returns bytes moved. */
static ssize_t rb_read_to_user(struct ring_buffer *r,
                               char __user *ubuf, size_t len)
{
    size_t to_read = min(len, r->count);
    size_t read = 0;

    while (read < to_read) {
        size_t chunk = min(to_read - read, r->capacity - r->tail);
        if (copy_to_user(ubuf + read, r->data + r->tail, chunk))
            return -EFAULT;
        r->tail = (r->tail + chunk) % r->capacity;
        read += chunk;
    }
    r->count -= read;
    return read;
}

/* ------------------------------------------------------------------ */
/* file_operations callbacks                                           */
/* ------------------------------------------------------------------ */

static int ringbuf_open(struct inode *inode, struct file *file)
{
    pr_info("ringbuf: opened (pid=%d)\n", current->pid);
    return 0;
}

static int ringbuf_release(struct inode *inode, struct file *file)
{
    pr_info("ringbuf: closed (pid=%d)\n", current->pid);
    return 0;
}

static ssize_t ringbuf_read(struct file *file, char __user *ubuf,
                            size_t len, loff_t *off)
{
    ssize_t ret;

    if (mutex_lock_interruptible(&rb.lock))
        return -ERESTARTSYS;

    /* Block until data is available (unless O_NONBLOCK). */
    while (rb.count == 0) {
        mutex_unlock(&rb.lock);
        if (file->f_flags & O_NONBLOCK)
            return -EAGAIN;
        pr_debug("ringbuf: reader %d sleeping (empty)\n", current->pid);
        if (wait_event_interruptible(rb.read_wq, rb.count > 0))
            return -ERESTARTSYS;      /* interrupted by a signal */
        if (mutex_lock_interruptible(&rb.lock))
            return -ERESTARTSYS;
    }

    ret = rb_read_to_user(&rb, ubuf, len);
    mutex_unlock(&rb.lock);

    /* We freed space: wake any writer that was blocked on a full buffer. */
    if (ret > 0)
        wake_up_interruptible(&rb.write_wq);

    pr_debug("ringbuf: read %zd bytes (count now %zu)\n", ret, rb.count);
    return ret;
}

static ssize_t ringbuf_write(struct file *file, const char __user *ubuf,
                             size_t len, loff_t *off)
{
    ssize_t ret;

    if (mutex_lock_interruptible(&rb.lock))
        return -ERESTARTSYS;

    /* Block until there is room (unless O_NONBLOCK). */
    while (rb_free_space(&rb) == 0) {
        mutex_unlock(&rb.lock);
        if (file->f_flags & O_NONBLOCK)
            return -EAGAIN;
        pr_debug("ringbuf: writer %d sleeping (full)\n", current->pid);
        if (wait_event_interruptible(rb.write_wq, rb_free_space(&rb) > 0))
            return -ERESTARTSYS;
        if (mutex_lock_interruptible(&rb.lock))
            return -ERESTARTSYS;
    }

    ret = rb_write_from_user(&rb, ubuf, len);
    mutex_unlock(&rb.lock);

    /* We produced data: wake any reader blocked on an empty buffer. */
    if (ret > 0)
        wake_up_interruptible(&rb.read_wq);

    pr_debug("ringbuf: wrote %zd bytes (count now %zu)\n", ret, rb.count);
    return ret;
}

/*
 * poll() lets user-space event loops (select/poll/epoll) wait on the device.
 * We report POLLIN when readable and POLLOUT when writable.
 */
static __poll_t ringbuf_poll(struct file *file, poll_table *wait)
{
    __poll_t mask = 0;

    poll_wait(file, &rb.read_wq, wait);
    poll_wait(file, &rb.write_wq, wait);

    mutex_lock(&rb.lock);
    if (rb.count > 0)
        mask |= EPOLLIN | EPOLLRDNORM;   /* readable */
    if (rb_free_space(&rb) > 0)
        mask |= EPOLLOUT | EPOLLWRNORM;  /* writable */
    mutex_unlock(&rb.lock);

    return mask;
}

static const struct file_operations ringbuf_fops = {
    .owner   = THIS_MODULE,
    .open    = ringbuf_open,
    .release = ringbuf_release,
    .read    = ringbuf_read,
    .write   = ringbuf_write,
    .poll    = ringbuf_poll,
    .llseek  = no_llseek,
};

/* ------------------------------------------------------------------ */
/* Module init / exit                                                  */
/* ------------------------------------------------------------------ */

static int __init ringbuf_init(void)
{
    int ret;

    if (capacity <= 0) {
        pr_err("ringbuf: invalid capacity %d\n", capacity);
        return -EINVAL;
    }

    /* 1. Allocate the buffer storage. */
    rb.data = kmalloc(capacity, GFP_KERNEL);
    if (!rb.data)
        return -ENOMEM;
    rb.capacity = capacity;
    rb.head = rb.tail = rb.count = 0;
    mutex_init(&rb.lock);
    init_waitqueue_head(&rb.read_wq);
    init_waitqueue_head(&rb.write_wq);

    /* 2. Ask the kernel for a device number (major/minor). */
    ret = alloc_chrdev_region(&dev_number, 0, 1, DEVICE_NAME);
    if (ret < 0) {
        pr_err("ringbuf: alloc_chrdev_region failed: %d\n", ret);
        goto err_free_buf;
    }

    /* 3. Register our fops with the char-device subsystem. */
    cdev_init(&ringbuf_cdev, &ringbuf_fops);
    ringbuf_cdev.owner = THIS_MODULE;
    ret = cdev_add(&ringbuf_cdev, dev_number, 1);
    if (ret < 0) {
        pr_err("ringbuf: cdev_add failed: %d\n", ret);
        goto err_unregister;
    }

    /* 4. Create /sys/class + /dev node so udev auto-creates /dev/ringbuf. */
    ringbuf_class = class_create(CLASS_NAME);
    if (IS_ERR(ringbuf_class)) {
        ret = PTR_ERR(ringbuf_class);
        goto err_cdev_del;
    }
    ringbuf_device = device_create(ringbuf_class, NULL, dev_number,
                                   NULL, DEVICE_NAME);
    if (IS_ERR(ringbuf_device)) {
        ret = PTR_ERR(ringbuf_device);
        goto err_class_destroy;
    }

    pr_info("ringbuf: loaded. /dev/%s major=%d capacity=%zu\n",
            DEVICE_NAME, MAJOR(dev_number), rb.capacity);
    return 0;

err_class_destroy:
    class_destroy(ringbuf_class);
err_cdev_del:
    cdev_del(&ringbuf_cdev);
err_unregister:
    unregister_chrdev_region(dev_number, 1);
err_free_buf:
    kfree(rb.data);
    return ret;
}

static void __exit ringbuf_exit(void)
{
    device_destroy(ringbuf_class, dev_number);
    class_destroy(ringbuf_class);
    cdev_del(&ringbuf_cdev);
    unregister_chrdev_region(dev_number, 1);
    kfree(rb.data);
    pr_info("ringbuf: unloaded\n");
}

module_init(ringbuf_init);
module_exit(ringbuf_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Virtualization Ramp-up");
MODULE_DESCRIPTION("Virtual character device backed by a kernel ring buffer");
MODULE_VERSION("1.0");
