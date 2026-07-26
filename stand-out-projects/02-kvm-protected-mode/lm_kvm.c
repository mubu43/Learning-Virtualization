/*
 * lm_kvm - a KVM hypervisor that boots a 64-bit guest with paging.
 * ---------------------------------------------------------------------------
 * Stand-out project #2. This is the *significant enhancement* over the Stage 4
 * real-mode hypervisor: here we bring the guest CPU all the way up to 64-bit
 * long mode, which requires manually building:
 *
 *   - a GDT (via KVM's segment cache) with a 64-bit code segment (L=1)
 *   - a 4-level page table hierarchy (PML4 -> PDPT -> PD) identity-mapping
 *     the first 2 MiB using a single 2 MiB large page
 *   - the control registers that enable protected mode + paging + long mode:
 *       CR0.PE, CR0.PG, CR4.PAE, EFER.LME/LMA, CR3 = PML4 base
 *
 * It then runs 64-bit guest code that prints a string to the serial port
 * (each `out` is a VM_EXIT) and demonstrates a simple *hypercall* via a
 * dedicated I/O port, before halting.
 *
 * Compare with ../../newbie-ramp-up/stage-4 (real mode, no page tables).
 * Together they show the full progression from real mode to paged long mode.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/kvm.h>

/* ---- Guest physical memory layout (inside our single mapped region). ---- */
#define GUEST_RAM_SIZE   (2 * 1024 * 1024)  /* 2 MiB, matches the large page  */
#define PML4_ADDR        0x2000
#define PDPT_ADDR        0x3000
#define PD_ADDR          0x4000
#define CODE_ADDR        0x1000
#define STRING_ADDR      0x8000
#define STACK_ADDR       0x6000

#define SERIAL_PORT      0x3f8   /* guest OUTs a byte here -> we print it     */
#define HYPERCALL_PORT   0x00ff  /* guest OUTs here -> we handle a "hypercall"*/

/* ---- x86 control-register / paging bits. ---- */
#define CR0_PE   (1u << 0)
#define CR0_MP   (1u << 1)
#define CR0_ET   (1u << 4)
#define CR0_NE   (1u << 5)
#define CR0_WP   (1u << 16)
#define CR0_AM   (1u << 18)
#define CR0_PG   (1u << 31)
#define CR4_PAE  (1u << 5)
#define EFER_LME (1u << 8)
#define EFER_LMA (1u << 10)

#define PTE_P    (1ull << 0)     /* present   */
#define PTE_RW   (1ull << 1)     /* writable  */
#define PTE_PS   (1ull << 7)     /* page size (2 MiB at PD level) */

/*
 * 64-bit guest program (hand-assembled, see guest64.asm). Loaded at CODE_ADDR.
 *
 *   mov edx, 0x3f8          ; BA F8 03 00 00   serial data port
 *   mov rsi, 0x8000         ; 48 BE 00 80 00 00 00 00 00 00   -> string
 * next:
 *   mov al, [rsi]           ; 8A 06
 *   cmp al, 0               ; 3C 00
 *   je  hyper               ; 74 06
 *   out dx, al              ; EE               print char (VM_EXIT_IO)
 *   inc rsi                 ; 48 FF C6
 *   jmp next                ; EB F4
 * hyper:
 *   mov edx, 0x00ff         ; BA FF 00 00 00   hypercall port
 *   mov al, 0x2A            ; B0 2A            payload 42
 *   out dx, al              ; EE               -> host hypercall handler
 *   hlt                     ; F4               stop (VM_EXIT_HLT)
 */
static const uint8_t guest_code[] = {
    0xBA, 0xF8, 0x03, 0x00, 0x00,                         /* mov edx,0x3f8   */
    0x48, 0xBE, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* mov rsi,0x8000 */
    0x8A, 0x06,                                           /* mov al,[rsi]    */
    0x3C, 0x00,                                           /* cmp al,0        */
    0x74, 0x06,                                           /* je hyper (+6)   */
    0xEE,                                                 /* out dx,al       */
    0x48, 0xFF, 0xC6,                                     /* inc rsi         */
    0xEB, 0xF4,                                           /* jmp next (-12)  */
    0xBA, 0xFF, 0x00, 0x00, 0x00,                         /* mov edx,0x00ff  */
    0xB0, 0x2A,                                           /* mov al,0x2A     */
    0xEE,                                                 /* out dx,al       */
    0xF4,                                                 /* hlt             */
};

static const char guest_message[] = "Hello from 64-bit long mode!\n";

static void die(const char *what)
{
    fprintf(stderr, "lm_kvm: %s: %s\n", what, strerror(errno));
    exit(1);
}

/*
 * Build the 4-level page tables in guest memory and configure sregs for
 * 64-bit long mode. Identity-maps guest-virtual == guest-physical for the
 * first 2 MiB using a single large page at the PD level.
 */
static void setup_long_mode(uint8_t *mem, struct kvm_sregs *sregs)
{
    uint64_t *pml4 = (uint64_t *)(mem + PML4_ADDR);
    uint64_t *pdpt = (uint64_t *)(mem + PDPT_ADDR);
    uint64_t *pd   = (uint64_t *)(mem + PD_ADDR);

    pml4[0] = PTE_P | PTE_RW | PDPT_ADDR;
    pdpt[0] = PTE_P | PTE_RW | PD_ADDR;
    pd[0]   = PTE_P | PTE_RW | PTE_PS | 0x0;  /* 2 MiB page mapping 0..2MiB   */

    sregs->cr3  = PML4_ADDR;
    sregs->cr4  = CR4_PAE;
    sregs->cr0  = CR0_PE | CR0_MP | CR0_ET | CR0_NE | CR0_WP | CR0_AM | CR0_PG;
    sregs->efer = EFER_LME | EFER_LMA;

    /*
     * Describe a flat 64-bit code segment and matching data segments directly
     * in the segment cache. KVM loads these into the hidden segment registers,
     * so we do not need a GDT resident in guest memory for this minimal setup.
     */
    struct kvm_segment seg = {
        .base     = 0,
        .limit    = 0xffffffff,
        .selector = 1 << 3,     /* index 1, RPL 0 */
        .present  = 1,
        .type     = 11,         /* execute/read, accessed (code)          */
        .dpl      = 0,
        .db       = 0,          /* must be 0 in long mode                 */
        .s        = 1,          /* code/data (not system)                 */
        .l        = 1,          /* 64-bit code segment                    */
        .g        = 1,          /* 4 KiB granularity                      */
    };
    sregs->cs = seg;

    seg.type     = 3;           /* read/write, accessed (data)            */
    seg.selector = 2 << 3;
    seg.l        = 0;
    seg.db       = 1;
    sregs->ds = sregs->es = sregs->fs = sregs->gs = sregs->ss = seg;
}

int main(void)
{
    int kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm < 0)
        die("open(/dev/kvm)  [is /dev/kvm present and accessible?]");
    if (ioctl(kvm, KVM_GET_API_VERSION, NULL) != 12)
        die("KVM_GET_API_VERSION (want 12)");

    int vmfd = ioctl(kvm, KVM_CREATE_VM, 0UL);
    if (vmfd < 0)
        die("KVM_CREATE_VM");

    uint8_t *mem = mmap(NULL, GUEST_RAM_SIZE, PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED)
        die("mmap(guest RAM)");

    memcpy(mem + CODE_ADDR,   guest_code,    sizeof(guest_code));
    memcpy(mem + STRING_ADDR, guest_message, sizeof(guest_message));

    struct kvm_userspace_memory_region region = {
        .slot            = 0,
        .guest_phys_addr = 0,
        .memory_size     = GUEST_RAM_SIZE,
        .userspace_addr  = (uint64_t)mem,
    };
    if (ioctl(vmfd, KVM_SET_USER_MEMORY_REGION, &region) < 0)
        die("KVM_SET_USER_MEMORY_REGION");

    int vcpufd = ioctl(vmfd, KVM_CREATE_VCPU, 0UL);
    if (vcpufd < 0)
        die("KVM_CREATE_VCPU");

    int mmap_size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, NULL);
    if (mmap_size < (int)sizeof(struct kvm_run))
        die("KVM_GET_VCPU_MMAP_SIZE");
    struct kvm_run *run = mmap(NULL, mmap_size, PROT_READ | PROT_WRITE,
                               MAP_SHARED, vcpufd, 0);
    if (run == MAP_FAILED)
        die("mmap(kvm_run)");

    /* Configure long mode + paging. */
    struct kvm_sregs sregs;
    if (ioctl(vcpufd, KVM_GET_SREGS, &sregs) < 0)
        die("KVM_GET_SREGS");
    setup_long_mode(mem, &sregs);
    if (ioctl(vcpufd, KVM_SET_SREGS, &sregs) < 0)
        die("KVM_SET_SREGS");

    struct kvm_regs regs = {
        .rip    = CODE_ADDR,
        .rsp    = STACK_ADDR,
        .rflags = 0x2,
    };
    if (ioctl(vcpufd, KVM_SET_REGS, &regs) < 0)
        die("KVM_SET_REGS");

    printf("lm_kvm: booting 64-bit guest...\n");
    printf("lm_kvm: guest output => ");
    fflush(stdout);

    for (;;) {
        if (ioctl(vcpufd, KVM_RUN, NULL) < 0)
            die("KVM_RUN");

        switch (run->exit_reason) {
        case KVM_EXIT_IO: {
            char *p = (char *)run + run->io.data_offset;
            if (run->io.direction == KVM_EXIT_IO_OUT &&
                run->io.port == SERIAL_PORT) {
                for (uint32_t i = 0; i < run->io.count; i++)
                    putchar(p[i * run->io.size]);
                fflush(stdout);
            } else if (run->io.direction == KVM_EXIT_IO_OUT &&
                       run->io.port == HYPERCALL_PORT) {
                /* A "hypercall": the guest hands us a value out-of-band. */
                printf("\nlm_kvm: hypercall received, arg=%u\n",
                       (unsigned char)p[0]);
            } else {
                fprintf(stderr, "\nlm_kvm: unhandled IO port=0x%x\n",
                        run->io.port);
            }
            break;
        }
        case KVM_EXIT_HLT:
            printf("lm_kvm: guest HLT — VM stopped.\n");
            goto done;
        case KVM_EXIT_FAIL_ENTRY:
            fprintf(stderr, "\nlm_kvm: FAIL_ENTRY reason=0x%llx "
                    "(check sregs/page tables)\n",
                    (unsigned long long)run->fail_entry.hardware_entry_failure_reason);
            goto done;
        case KVM_EXIT_INTERNAL_ERROR:
            fprintf(stderr, "\nlm_kvm: INTERNAL_ERROR suberror=0x%x\n",
                    run->internal.suberror);
            goto done;
        case KVM_EXIT_SHUTDOWN:
            fprintf(stderr, "\nlm_kvm: triple fault (SHUTDOWN) — bad paging?\n");
            goto done;
        default:
            fprintf(stderr, "\nlm_kvm: unexpected exit %u\n", run->exit_reason);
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
