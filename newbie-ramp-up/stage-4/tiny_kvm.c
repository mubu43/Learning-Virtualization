/*
 * tiny_kvm - a minimalist KVM-based hypervisor (Stage 4).
 * ---------------------------------------------------------------------------
 * The capstone of the ramp-up. Instead of software-emulating a CPU (Stage 3),
 * we ask the *real* CPU to run guest code directly using Intel VT-x / AMD-V,
 * exposed by Linux through the /dev/kvm ioctl API.
 *
 * What this program does, end to end:
 *   1. open /dev/kvm and create a virtual machine
 *   2. allocate a slab of host memory and map it as the guest's physical RAM
 *   3. copy a tiny 16-bit real-mode program (and its data string) into guest RAM
 *   4. create a virtual CPU and point it at the guest code
 *   5. KVM_RUN the vCPU; the hardware executes guest instructions natively
 *   6. when the guest executes `out dx, al` to the serial port, the CPU traps
 *      back to us with a KVM_EXIT_IO (a "VM_EXIT"); we print the byte
 *   7. when the guest executes `hlt`, we stop.
 *
 * The guest prints "Hello, KVM!" to our terminal — one character per VM_EXIT.
 * See README.md for the architecture and the from-scratch build guide.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/kvm.h>

/* Guest physical layout inside our mapped RAM. */
#define GUEST_RAM_SIZE  0x100000     /* 1 MiB of guest physical memory     */
#define CODE_ADDR       0x1000       /* where guest code is loaded          */
#define STRING_ADDR     0x8000       /* where the message string lives      */
#define SERIAL_PORT     0x3f8        /* COM1; guest OUTs here to print       */

/*
 * The guest program: 16-bit real-mode x86 machine code, hand-assembled.
 * Equivalent assembly (see guest.asm):
 *
 *     mov dx, 0x3f8      ; BA F8 03   -> COM1 serial port
 *     mov si, 0x8000     ; BE 00 80   -> pointer to the string
 *   next:
 *     mov al, [si]       ; 8A 04      -> load next char (DS:SI, DS base = 0)
 *     cmp al, 0          ; 3C 00      -> NUL terminator?
 *     je  done           ; 74 04
 *     out dx, al         ; EE         -> write char to serial (=> VM_EXIT_IO)
 *     inc si             ; 46
 *     jmp next           ; EB F6
 *   done:
 *     hlt                ; F4         -> stop (=> VM_EXIT_HLT)
 */
static const unsigned char guest_code[] = {
    0xBA, 0xF8, 0x03,   /* mov dx, 0x03f8 */
    0xBE, 0x00, 0x80,   /* mov si, 0x8000 */
    0x8A, 0x04,         /* mov al, [si]   */
    0x3C, 0x00,         /* cmp al, 0      */
    0x74, 0x04,         /* je done (+4)   */
    0xEE,               /* out dx, al     */
    0x46,               /* inc si         */
    0xEB, 0xF6,         /* jmp next (-10) */
    0xF4                /* hlt            */
};

static const char guest_message[] = "Hello, KVM!\n";

/* Small helper: fail loudly with the failing syscall's errno. */
static void die(const char *what)
{
    fprintf(stderr, "tiny_kvm: %s: %s\n", what, strerror(errno));
    exit(1);
}

int main(void)
{
    /* ----- 1. Open the KVM device and sanity-check the API version. ----- */
    int kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm < 0)
        die("open(/dev/kvm)  [is KVM available? check /dev/kvm perms]");

    int api = ioctl(kvm, KVM_GET_API_VERSION, NULL);
    if (api < 0)
        die("KVM_GET_API_VERSION");
    if (api != 12) {
        fprintf(stderr, "tiny_kvm: unexpected KVM API version %d (want 12)\n", api);
        return 1;
    }

    /* ----- 2. Create the VM. ----- */
    int vmfd = ioctl(kvm, KVM_CREATE_VM, 0UL);
    if (vmfd < 0)
        die("KVM_CREATE_VM");

    /* ----- 3. Allocate host memory and register it as guest RAM. ----- */
    void *mem = mmap(NULL, GUEST_RAM_SIZE, PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED)
        die("mmap(guest RAM)");

    /* Copy the program and its data string into guest physical memory. */
    memcpy((char *)mem + CODE_ADDR,   guest_code,    sizeof(guest_code));
    memcpy((char *)mem + STRING_ADDR, guest_message, sizeof(guest_message));

    struct kvm_userspace_memory_region region = {
        .slot            = 0,
        .flags           = 0,
        .guest_phys_addr = 0,                   /* guest sees this at phys 0 */
        .memory_size     = GUEST_RAM_SIZE,
        .userspace_addr  = (uint64_t)mem,
    };
    if (ioctl(vmfd, KVM_SET_USER_MEMORY_REGION, &region) < 0)
        die("KVM_SET_USER_MEMORY_REGION");

    /* ----- 4. Create a virtual CPU and map its shared run structure. ----- */
    int vcpufd = ioctl(vmfd, KVM_CREATE_VCPU, 0UL);
    if (vcpufd < 0)
        die("KVM_CREATE_VCPU");

    int mmap_size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, NULL);
    if (mmap_size < 0)
        die("KVM_GET_VCPU_MMAP_SIZE");
    if (mmap_size < (int)sizeof(struct kvm_run)) {
        fprintf(stderr, "tiny_kvm: KVM_GET_VCPU_MMAP_SIZE too small\n");
        return 1;
    }

    /* The kvm_run structure is the shared mailbox between us and the vCPU. */
    struct kvm_run *run = mmap(NULL, mmap_size, PROT_READ | PROT_WRITE,
                               MAP_SHARED, vcpufd, 0);
    if (run == MAP_FAILED)
        die("mmap(kvm_run)");

    /* ----- 5. Configure the vCPU for 16-bit real mode. ----- */
    struct kvm_sregs sregs;
    if (ioctl(vcpufd, KVM_GET_SREGS, &sregs) < 0)
        die("KVM_GET_SREGS");

    /*
     * In real mode the linear address is segment.base + offset. We flatten all
     * segment bases to 0 so guest offsets equal guest physical addresses.
     * (CR0.PE stays 0 as returned, i.e. real mode.)
     */
    sregs.cs.base = 0; sregs.cs.selector = 0;
    sregs.ds.base = 0; sregs.ds.selector = 0;
    sregs.es.base = 0; sregs.es.selector = 0;
    sregs.ss.base = 0; sregs.ss.selector = 0;
    if (ioctl(vcpufd, KVM_SET_SREGS, &sregs) < 0)
        die("KVM_SET_SREGS");

    struct kvm_regs regs = {
        .rip    = CODE_ADDR,   /* start executing at the loaded code       */
        .rsp    = 0x8000,      /* a stack, just below the string is fine    */
        .rflags = 0x2,         /* bit 1 is reserved and must be set         */
    };
    if (ioctl(vcpufd, KVM_SET_REGS, &regs) < 0)
        die("KVM_SET_REGS");

    /* ----- 6. Run the guest, servicing VM_EXITs until it halts. ----- */
    printf("tiny_kvm: guest output => ");
    fflush(stdout);

    for (;;) {
        if (ioctl(vcpufd, KVM_RUN, NULL) < 0)
            die("KVM_RUN");

        switch (run->exit_reason) {
        case KVM_EXIT_IO:
            /*
             * The guest executed an I/O instruction. For OUT to the serial
             * port we read the byte the guest placed in the shared run area
             * and emit it to our terminal. This is exactly how a real
             * hypervisor implements an emulated device.
             */
            if (run->io.direction == KVM_EXIT_IO_OUT &&
                run->io.port == SERIAL_PORT) {
                char *p = (char *)run + run->io.data_offset;
                for (uint32_t i = 0; i < run->io.count; i++)
                    putchar(p[i * run->io.size]);
                fflush(stdout);
            } else {
                fprintf(stderr,
                    "\ntiny_kvm: unhandled I/O %s port=0x%x size=%u\n",
                    run->io.direction == KVM_EXIT_IO_OUT ? "out" : "in",
                    run->io.port, run->io.size);
            }
            break;

        case KVM_EXIT_HLT:
            printf("tiny_kvm: guest executed HLT — shutting down VM.\n");
            goto done;

        case KVM_EXIT_FAIL_ENTRY:
            fprintf(stderr,
                "\ntiny_kvm: KVM_EXIT_FAIL_ENTRY reason=0x%llx\n",
                (unsigned long long)run->fail_entry.hardware_entry_failure_reason);
            goto done;

        case KVM_EXIT_INTERNAL_ERROR:
            fprintf(stderr, "\ntiny_kvm: KVM_EXIT_INTERNAL_ERROR suberror=0x%x\n",
                    run->internal.suberror);
            goto done;

        case KVM_EXIT_SHUTDOWN:
            fprintf(stderr, "\ntiny_kvm: guest triple-faulted (KVM_EXIT_SHUTDOWN)\n");
            goto done;

        default:
            fprintf(stderr, "\ntiny_kvm: unexpected exit_reason %u\n",
                    run->exit_reason);
            goto done;
        }
    }

done:
    munmap(run, mmap_size);
    close(vcpufd);
    munmap(mem, GUEST_RAM_SIZE);
    close(vmfd);
    close(kvm);
    return 0;
}
