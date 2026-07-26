# Stage 2 — `ringbuf_dev`: A Virtual Character Device with a Kernel Ring Buffer

> Part of the virtualization ramp-up. This is where your code leaves user
> space and starts **running inside the operating system core**. It targets
> the "kernel mode debugging", "buses/interrupts", and "Linux distro
> experience" requirements head-on.

---

## 1. Objective

Write a loadable Linux kernel module (`.ko`) that presents a **virtual
character device** at `/dev/ringbuf`. It behaves like a pipe implemented as a
device:

- A process `write()`s bytes → they land in a fixed-size **circular buffer**
  living in kernel memory.
- Another process `read()`s bytes → they come out in FIFO order.
- Readers **block** when the buffer is empty; writers **block** when it is
  full. `O_NONBLOCK` returns `-EAGAIN` instead. `poll()`/`select()`/`epoll`
  are supported for event-driven callers.

You are building the classic **producer/consumer** primitive, but entirely in
kernel space, using kernel-only APIs.

---

## 2. Why this matters for virtualization

Device drivers *are* the contract between software and hardware — and a
hypervisor's whole job is to fake that hardware convincingly.

| Driver concept here          | Virtualization analogue                          |
|------------------------------|--------------------------------------------------|
| Character device `read/write`| A guest touching an emulated device's registers  |
| Ring buffer                  | virtio vrings; DMA descriptor rings              |
| `copy_to/from_user`          | The host/guest memory boundary (`VM_EXIT` on MMIO)|
| Wait queues + wakeups        | Interrupt injection: "data ready, wake the guest"|
| Mutex / spinlock discipline  | Serializing vCPU access to shared device state    |
| `dmesg`/`printk` debugging   | Tracing guest/host interactions                  |

When you later handle a KVM `VM_EXIT` for an I/O port (Stage 4), it is the
same shape as this driver's `read`/`write` dispatch.

---

## 3. Kernel-space vs user-space: the rules that changed

Kernel programming removes the safety net you relied on in Stage 1:

- **No `malloc`/`free`** → use `kmalloc`/`kfree` (with a `GFP_` allocation
  flag describing the context).
- **No `printf`** → use `printk`/`pr_info`/`pr_err`/`pr_debug`, viewed with
  `dmesg`.
- **No standard C library** at all — only the kernel's own APIs.
- **You cannot dereference a user pointer directly.** User addresses may be
  paged out, invalid, or malicious. You must go through `copy_from_user` /
  `copy_to_user`, which fault safely.
- **A bug does not crash your program — it can panic the machine.** Hence the
  QEMU + GDB workflow below, so a mistake kills a throwaway VM, not your host.
- **Everything is concurrent.** Multiple CPUs can enter your callbacks at
  once; you must lock shared state.

---

## 4. Architecture

```
   user space         |   kernel space
                       |
 +---------------+     |   +-------------------------------------------+
 | app: write()  |─────┼──►| ringbuf_write()                           |
 +---------------+     |   |   mutex_lock                              |
                       |   |   wait_event(write_wq) if full            |
 +---------------+     |   |   copy_from_user → rb_write_from_user     |
 | app: read()   |◄────┼───|   wake_up(read_wq)                        |
 +---------------+     |   +-------------------------------------------+
                       |            │ operates on
                       |            ▼
                       |   +-------------------------------------------+
                       |   |  struct ring_buffer                       |
                       |   |   data[capacity], head, tail, count       |
                       |   |   lock (mutex), read_wq, write_wq         |
                       |   +-------------------------------------------+
                       |
   /dev/ringbuf  ◄───── device_create() ◄── cdev_add() ◄── alloc_chrdev_region()
```

### The four registration steps (in `ringbuf_init`)

1. **`alloc_chrdev_region`** — ask the kernel to reserve a `(major, minor)`
   device number dynamically (never hard-code a major).
2. **`cdev_init` + `cdev_add`** — bind our `file_operations` table to that
   device number so the VFS routes `open/read/write` to our callbacks.
3. **`class_create`** — create `/sys/class/ringbuf_class` so udev knows about
   the device.
4. **`device_create`** — publish the device so udev auto-creates the
   `/dev/ringbuf` node.

`ringbuf_exit` unwinds these in reverse; `init` also uses `goto` cleanup
labels so a failure at any step frees exactly what was already allocated —
the standard kernel error-handling pattern.

### The ring buffer

```c
struct ring_buffer {
    char           *data;      // kmalloc'd storage
    size_t          capacity;  // total bytes
    size_t          head;      // producer index (next write)
    size_t          tail;      // consumer index (next read)
    size_t          count;     // valid bytes currently stored
    struct mutex    lock;      // guards ALL of the above
    wait_queue_head_t read_wq; // readers sleep here when empty
    wait_queue_head_t write_wq;// writers sleep here when full
};
```

`count` is tracked explicitly so "empty" (`count == 0`) and "full"
(`count == capacity`) are unambiguous — no need to waste a slot. Writes and
reads copy in **two chunks** to handle wrap-around at the end of `data`.

---

## 5. Important design decisions

1. **Mutex, not spinlock.** Our critical sections call `copy_to/from_user`,
   which **may sleep** (a user page could fault). You may only sleep while
   holding a mutex, never a spinlock. If this device were driven from
   interrupt context, we would restructure to copy outside the lock and use a
   spinlock instead. This trade-off is the single most important kernel-locking
   lesson.

2. **Blocking via `wait_event_interruptible`.** When empty, a reader releases
   the mutex and sleeps on `read_wq`; a writer wakes it with
   `wake_up_interruptible(&read_wq)` after producing. `_interruptible` means a
   signal (Ctrl-C) can break the sleep and return `-ERESTARTSYS` — a
   responsive, well-behaved driver.

3. **Re-check the condition after waking (the `while` loop).** Wakeups can be
   spurious and multiple readers may race for the same bytes, so we loop:
   sleep → reacquire lock → re-test `count`. Never use an `if`.

4. **Honor `O_NONBLOCK`.** Non-blocking callers get `-EAGAIN` immediately
   instead of sleeping — required for `poll`/`epoll` event loops to work.

5. **`copy_*_user` return value is checked.** A non-zero return means some
   bytes could not be copied (bad user pointer) → return `-EFAULT`. Ignoring
   this is a security hole (OWASP-style improper input handling, kernel edition).

6. **`goto`-based cleanup in `init`.** Each resource acquired has a matching
   unwind label, so partial-initialization failures never leak.

7. **A module parameter (`capacity`).** Exposed via `module_param` so you can
   `insmod ringbuf_dev.ko capacity=65536` — teaches the module-parameter and
   sysfs surface.

---

## 6. End-to-end walkthrough

`rb_test demo` forks a consumer and a producer:

1. **Consumer** opens `/dev/ringbuf` `O_RDONLY` and calls `read()`.
   → VFS dispatches to `ringbuf_read`. Buffer is empty (`count == 0`), so it
   drops the mutex and `wait_event_interruptible(read_wq, count > 0)` puts the
   task to sleep. The CPU is free to run other work.
2. **Producer** (after `sleep(1)`) opens `O_WRONLY` and `write()`s a string.
   → `ringbuf_write` takes the mutex, `copy_from_user` moves the bytes into
   `data` at `head`, advances `head`/`count`, drops the mutex, and calls
   `wake_up_interruptible(read_wq)`.
3. The sleeping consumer wakes, re-acquires the mutex, sees `count > 0`,
   `copy_to_user`s the bytes out from `tail`, advances `tail`/`count`, and
   `wake_up_interruptible(write_wq)` in case a writer was blocked on "full".
4. Both processes exit; `dmesg` shows the open/close/read/write trace.

The head/tail indices chase each other around the buffer forever — that is the
"circular" in circular buffer.

---

## 7. How the modules interact

```
insmod ─► ringbuf_init ─► alloc_chrdev_region ─► cdev_add ─► device_create ─► /dev/ringbuf
                                   │
                                   └─ file_operations table
                                         ├─ open    ─► ringbuf_open
                                         ├─ read    ─► ringbuf_read  ─┐
                                         ├─ write   ─► ringbuf_write ─┼─► struct ring_buffer
                                         ├─ poll    ─► ringbuf_poll  ─┘        (mutex + wait queues)
                                         └─ release ─► ringbuf_release

rmmod  ─► ringbuf_exit ─► device_destroy ─► class_destroy ─► cdev_del ─► unregister_chrdev_region ─► kfree
```

---

## 8. Build & run

> **Requires kernel headers for your running kernel.** On Debian/Ubuntu:
> `sudo apt-get install linux-headers-$(uname -r) build-essential`.
> On a bare-minimum WSL kernel these headers frequently do not exist — read
> the "A note on WSL" section before expecting a build.

```bash
cd newbie-ramp-up/stage-2

make                 # builds ringbuf_dev.ko
make user            # builds ./rb_test

sudo make load       # insmod; creates /dev/ringbuf
dmesg | tail         # see "ringbuf: loaded ..."

./rb_test write "hello kernel"
./rb_test read 64            # -> hello kernel
./rb_test demo               # blocking producer/consumer demo

sudo make unload     # rmmod
```

Quick manual test without the helper:

```bash
echo "raw bytes" | sudo tee /dev/ringbuf     # write
sudo cat /dev/ringbuf                          # read (Ctrl-C to stop)
```

### A note on WSL and safe debugging

The standard WSL2 kernel is custom-built and usually ships **without** the
matching headers, so `make` may fail with
`/lib/modules/$(uname -r)/build: No such file or directory`. Two options:

1. **Install headers** for a distro kernel you control, or
2. **Use QEMU** (recommended, and what the job description wants): build a
   small kernel + BusyBox initramfs, boot it in QEMU, and load the module
   there. A bug then panics the *VM*, not your machine.

### GDB + QEMU: step-debugging a live module

```bash
# 1. Boot your test kernel in QEMU with a GDB stub and no KASLR:
qemu-system-x86_64 -kernel bzImage -initrd initramfs.cpio.gz \
    -append "console=ttyS0 nokaslr" -nographic -s -S
#   -s  : open gdbserver on tcp::1234
#   -S  : freeze the CPU at start until gdb connects

# 2. In another terminal, attach and tell gdb where the module loaded:
gdb vmlinux
(gdb) target remote :1234
#   after insmod inside the guest, read the .text address from
#   /sys/module/ringbuf_dev/sections/.text, then:
(gdb) add-symbol-file ringbuf_dev.ko <that_text_address>
(gdb) break ringbuf_write
(gdb) continue
```

Now every `write()` to `/dev/ringbuf` breaks into GDB with full source-level
stepping — catch a bad pointer *before* it panics the kernel.

---

## 9. How to build a driver like this from the ground up

**Step 1 — "Hello, kernel."**
Write the smallest module: `module_init`/`module_exit` that just `pr_info`s.
`insmod`, check `dmesg`, `rmmod`. This validates your build environment before
anything else. Get `MODULE_LICENSE("GPL")` right or symbols won't resolve.

**Step 2 — Register a character device.**
Add `alloc_chrdev_region`, a `file_operations` with stub `open`/`release`,
`cdev_init`/`cdev_add`, and `class_create`/`device_create`. Confirm
`/dev/ringbuf` appears. Wire up the `goto` cleanup ladder now, while it's small.

**Step 3 — Trivial read/write.**
Implement `read` that returns a fixed string via `copy_to_user`, and `write`
that just logs the byte count. Test with `cat` and `echo > /dev/ringbuf`.
This nails the user/kernel copy boundary.

**Step 4 — The ring buffer (single-threaded).**
Add `struct ring_buffer` with `head/tail/count` and the two-chunk wrap-around
copy helpers. Ignore concurrency for now: write then read back, verify FIFO
order and wrap-around by filling past `capacity`.

**Step 5 — Locking.**
Add the mutex around every access to the buffer fields. Reason explicitly:
"can this path sleep?" → yes (`copy_*_user`) → mutex is correct, not spinlock.

**Step 6 — Blocking I/O.**
Add `read_wq`/`write_wq` wait queues. Reader sleeps when empty, writer wakes
it; writer sleeps when full, reader wakes it. Use the `while (condition)`
re-check pattern and `wait_event_interruptible`. Honor `O_NONBLOCK`.

**Step 7 — `poll()`.**
Add the `poll` callback so `select`/`epoll` work; register both wait queues
with `poll_wait` and report `EPOLLIN`/`EPOLLOUT`.

**Step 8 — Harden & debug.**
Check every return value, test signal interruption (`-ERESTARTSYS`), run under
QEMU+GDB, and stress with concurrent writers/readers.

**Debugging checklist**
- `dmesg -w` in one terminal to watch `pr_*` output live.
- `sudo cat /proc/kallsyms | grep ringbuf` — confirm symbols loaded.
- Deliberately pass a bad pointer to prove `-EFAULT` handling.
- Fill the buffer and confirm a writer blocks, then reading unblocks it.

---

## 10. Files

| File              | Purpose                                                  |
|-------------------|----------------------------------------------------------|
| `ringbuf_dev.c`   | The kernel module: char device + ring buffer + locking.  |
| `rb_test.c`       | User-space helper (`write`/`read`/`demo`).               |
| `Makefile`        | Kbuild rules + `load`/`unload`/`user` convenience targets.|
| `README.md`       | This document.                                           |

---

## 11. Further reading

- Corbet, Rubini & Kroah-Hartman, *Linux Device Drivers, 3rd ed.* — chapters
  on char drivers, concurrency, and blocking I/O (the canonical text).
- `Documentation/driver-api/` and `Documentation/dev-tools/gdb-kernel-debugging.rst`
  in the kernel source tree.
- `man 9 copy_to_user`, `wait_event_interruptible`, `kmalloc`.
