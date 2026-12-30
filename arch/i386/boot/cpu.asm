;      This file is part of the KoraOS project.
;  Copyright (C) 2015  <Fabien Bavent>
;
;  This program is free software: you can redistribute it and/or modify
;  it under the terms of the GNU Affero General Public License as
;  published by the Free Software Foundation, either version 3 of the
;  License, or (at your option) any later version.
;
;  This program is distributed in the hope that it will be useful,
;  but WITHOUT ANY WARRANTY; without even the implied warranty of
;  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
;  GNU Affero General Public License for more details.
;
;  You should have received a copy of the GNU Affero General Public License
;  along with this program.  If not, see <http://www.gnu.org/licenses/>.
; -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
; C P U   R O U T I N E S -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
use32

extern apic_ptr, cpu_kstacks, cpu_ids

%define KCS 0x8
%define KDS 0x10
%define KSS 0x18
%define UCS 0x23
%define UDS 0x2B
%define USS 0x33

%define TSS_BASE 0x1000
%define TSS_SIZE 128
%define TSS_SHIFT 7
%define TSS_ESP0 4
%define TSS_GDT 7

%define KSTACK_TOP 0x1FF0 ; KSTACK_PAGES * PAGE_SIZE - 16


; -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
; The TSS of each processor gives its number, reading the local APIC is slower
global cpu_no
cpu_no:
    str ax
    movzx eax, ax
    shr eax, 3
    jz .apic
    sub eax, TSS_GDT
    ret
.apic:
    mov eax, [apic_ptr]
    test eax, eax
    jnz .n
    ret
.n:
    mov eax, [eax + 0x20] ; Read APIC ID
    shr eax, 24
    movzx eax, byte [cpu_ids + eax]
    ret

; -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
global cpu_prepare
cpu_prepare:
    push ebp
    mov ebp, esp
    push edi
    mov edi, [ebp + 8] ; Get buffer
    mov eax, [ebp + 12] ; Read stack
    mov ecx, [ebp + 16] ; Read entry point
    add eax, KSTACK_TOP
    mov [edi + 20], ecx
    mov [edi + 12], eax
    mov [edi + 24], eax
    mov ecx, [ebp + 20] ; Read param
    sub eax, 4
    mov [eax], ecx
    sub eax, 4
    mov [edi + 16], eax
    pop edi
    leave
    ret

; -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
global cpu_save
cpu_save:
    mov eax, [esp + 4] ; Get buffer
    mov [eax], ebx ; Store EBX
    mov [eax + 4], esi ; Store ESI
    mov [eax + 8], edi ; Store EDI
    mov [eax + 12], ebp ; Store EBP
    lea ecx, [esp + 4] ; ESP
    mov [eax + 16], ecx ; Store ESP
    mov ecx, [esp] ; EIP
    mov [eax + 20], ecx ; Store EIP
    xor eax, eax
    ret


; -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
; cpu_restore(cpu_state_t *buf, splock_t *lock, size_t directory)
; The lock is released once we have left the stack of the previous task: from there
; another processor can run it. The new stack might be missing on the directory of
; the previous task, and the other way: use the kernel tables shared by both.
global cpu_restore
cpu_restore:
    mov edx, [esp + 4] ; Get buffer
    call cpu_no
    mov ecx, eax
    ; Set TSS
    shl ecx, TSS_SHIFT
    add ecx, TSS_BASE + TSS_ESP0
    mov eax, [edx + 24]
    mov [ecx], eax

    mov eax, [esp + 12] ; Directory
    mov ecx, [esp + 8] ; Lock
    mov esp, [edx + 16] ; Restore ESP
    mov cr3, eax
    push dword [edx + 20] ; EIP
    mov ebx, [edx] ; Restore EBX
    mov esi, [edx + 4] ; Restore ESI
    mov edi, [edx + 8] ; Restore EDI
    mov ebp, [edx + 12] ; Restore EBP
    mov dword [ecx], 0 ; Last use of the previous task, and of this buffer

    xor eax, eax
    inc eax
    sti
    ret


; -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
; cpu_halt(splock_t *lock)
global cpu_halt
cpu_halt:
    cli
    mov esi, [esp + 4]
    ; Get TSS Address
    call cpu_no
    mov ecx, eax
    shl eax, 7
    add eax, 0x1000
    mov edi, eax

    ; Get stack pointer
    mov ebx, [cpu_kstacks]
    mov eax, [ebx + ecx * 4]
    mov esp, eax

    ; We have left the stack of the previous task
    mov dword [esi], 0

    ; Prepare stack
    mov dword [esp + 0], cpu_halt.halt  ; eip
    mov dword [esp + 4], KCS  ; cs
    mov dword [esp + 8], 0x200  ; eflags

    ; Set TSS ESP0
    add edi, 4
    mov [edi], eax

    mov ax, KDS
    mov ds, ax
    mov es, ax

    iret

.halt:
    sti
    hlt
    pause
    jmp .halt


; -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
; int cpu_copy_user(void *dst, const void *src, size_t len)
; The only code of the kernel which reads or writes the memory of an application.
; Between `start` and `end` a page fault which can't be handled continues on
; `fault`, see x86_pgflt(). It returns zero, or -1 if a page is missing.
global cpu_copy_user, cpu_copy_user_start, cpu_copy_user_end, cpu_copy_user_fault
cpu_copy_user:
    push esi
    push edi
    mov edi, [esp + 12]
    mov esi, [esp + 16]
    mov edx, [esp + 20]
    cld
    mov ecx, edx
    shr ecx, 2
    and edx, 3
cpu_copy_user_start:
    rep movsd ; An aligned integer is copied at once, as required by the futexes
    mov ecx, edx
    rep movsb
cpu_copy_user_end:
    xor eax, eax
    pop edi
    pop esi
    ret
cpu_copy_user_fault:
    mov eax, -1
    pop edi
    pop esi
    ret


; -=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=
global cpu_usermode
cpu_usermode:
    cli
    mov ebx, [esp + 4]
    mov eax, [esp + 8]
    push USS ; Stack segment
    push eax ; User stack

    pushf ; Flags
    pop eax
    or eax, 0x200 ; Interupt flags (on)
    and eax, 0xffffbfff ; Nested task (off)
    push eax

    push UCS ; Code segment
    push ebx ; Instruction pointer

    push UDS ; Data segment
    pop ds

    iret
