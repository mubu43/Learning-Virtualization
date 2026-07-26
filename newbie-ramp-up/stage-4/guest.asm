; guest.asm - the 16-bit real-mode program our hypervisor runs (Stage 4).
;
; This is the human-readable source for the machine code embedded as the
; `guest_code[]` byte array in tiny_kvm.c. It is provided for reference and to
; let you regenerate/modify the bytes.
;
; It runs INSIDE the VM on the real CPU. Every `out dx, al` traps out to the
; host hypervisor as a KVM_EXIT_IO, which prints the character.
;
; Assemble to raw binary and dump bytes (optional; needs `nasm`):
;   nasm -f bin guest.asm -o guest.bin
;   xxd -i guest.bin        ; copy the bytes into tiny_kvm.c
;
; The bytes must match guest_code[] in tiny_kvm.c:
;   BA F8 03 BE 00 80 8A 04 3C 00 74 04 EE 46 EB F6 F4

BITS 16
org 0x1000              ; loaded at guest physical/linear 0x1000

_start:
    mov dx, 0x03f8      ; DX = COM1 serial data port
    mov si, 0x8000      ; SI = address of the message string (DS base = 0)

.next:
    mov al, [si]        ; AL = *si
    cmp al, 0           ; reached the NUL terminator?
    je  .done
    out dx, al          ; write AL to serial -> traps to host (VM_EXIT_IO)
    inc si              ; advance to the next character
    jmp .next

.done:
    hlt                 ; halt -> traps to host (VM_EXIT_HLT)

; The message string is NOT part of this assembled blob; the host copies
; "Hello, KVM!\n\0" into guest physical address 0x8000 separately.
