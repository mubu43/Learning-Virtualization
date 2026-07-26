; guest64.asm - the 64-bit long-mode guest for lm_kvm (project #2).
;
; Reference source for the guest_code[] byte array in lm_kvm.c. By the time
; this code runs, the host has already:
;   - built PML4/PDPT/PD page tables (identity map, one 2 MiB page)
;   - set CR0.PG|PE, CR4.PAE, EFER.LME|LMA, CR3 = PML4
;   - loaded a 64-bit code segment (L=1) into CS
; so we execute in full 64-bit mode with paging on.
;
; Assemble (optional, needs nasm):  nasm -f bin guest64.asm -o guest64.bin
; Bytes must match guest_code[] in lm_kvm.c.

BITS 64
org 0x1000

_start:
    mov edx, 0x3f8          ; serial data port (COM1)
    mov rsi, 0x8000         ; pointer to the message string

.next:
    mov al, [rsi]           ; load next char (paging translates the address)
    cmp al, 0               ; NUL terminator?
    je  .hyper
    out dx, al              ; print char -> VM_EXIT_IO to the host
    inc rsi
    jmp .next

.hyper:
    mov edx, 0x00ff         ; hypercall port
    mov al, 0x2A            ; argument = 42
    out dx, al              ; -> host hypercall handler (VM_EXIT_IO)
    hlt                     ; stop -> VM_EXIT_HLT

; The message string is copied to guest physical 0x8000 by the host, not
; assembled here.
