# Runs a test snippet natively: loads the 16 guest registers and xmm0-15, calls the snippet, stores them back.
# void run_native(uint64_t* regs, void* xmm, uint64_t target)
.intel_syntax noprefix
.text
.globl run_native
run_native:
	push rbx
	push rbp
	push r12
	push r13
	push r14
	push r15
	mov [rip + saved_rsp], rsp
	mov [rip + saved_regs], rdi
	mov [rip + saved_xmm], rsi
	mov [rip + saved_tgt], rdx
	movdqu xmm0, [rsi]
	movdqu xmm1, [rsi + 16]
	movdqu xmm2, [rsi + 32]
	movdqu xmm3, [rsi + 48]
	movdqu xmm4, [rsi + 64]
	movdqu xmm5, [rsi + 80]
	movdqu xmm6, [rsi + 96]
	movdqu xmm7, [rsi + 112]
	movdqu xmm8, [rsi + 128]
	movdqu xmm9, [rsi + 144]
	movdqu xmm10, [rsi + 160]
	movdqu xmm11, [rsi + 176]
	movdqu xmm12, [rsi + 192]
	movdqu xmm13, [rsi + 208]
	movdqu xmm14, [rsi + 224]
	movdqu xmm15, [rsi + 240]
	mov rax, [rdi]
	mov rcx, [rdi + 8]
	mov rdx, [rdi + 16]
	mov rbx, [rdi + 24]
	mov rbp, [rdi + 40]
	mov rsi, [rdi + 48]
	mov r8, [rdi + 64]
	mov r9, [rdi + 72]
	mov r10, [rdi + 80]
	mov r11, [rdi + 88]
	mov r12, [rdi + 96]
	mov r13, [rdi + 104]
	mov r14, [rdi + 112]
	mov r15, [rdi + 120]
	mov rsp, [rdi + 32]
	mov rdi, [rdi + 56]
	push 2
	popfq
	call [rip + saved_tgt]
	cld
	mov [rip + tmp_rdi], rdi
	mov rdi, [rip + saved_regs]
	mov [rdi], rax
	mov [rdi + 8], rcx
	mov [rdi + 16], rdx
	mov [rdi + 24], rbx
	mov [rdi + 32], rsp
	mov [rdi + 40], rbp
	mov [rdi + 48], rsi
	mov rax, [rip + tmp_rdi]
	mov [rdi + 56], rax
	mov [rdi + 64], r8
	mov [rdi + 72], r9
	mov [rdi + 80], r10
	mov [rdi + 88], r11
	mov [rdi + 96], r12
	mov [rdi + 104], r13
	mov [rdi + 112], r14
	mov [rdi + 120], r15
	mov rsi, [rip + saved_xmm]
	movdqu [rsi], xmm0
	movdqu [rsi + 16], xmm1
	movdqu [rsi + 32], xmm2
	movdqu [rsi + 48], xmm3
	movdqu [rsi + 64], xmm4
	movdqu [rsi + 80], xmm5
	movdqu [rsi + 96], xmm6
	movdqu [rsi + 112], xmm7
	movdqu [rsi + 128], xmm8
	movdqu [rsi + 144], xmm9
	movdqu [rsi + 160], xmm10
	movdqu [rsi + 176], xmm11
	movdqu [rsi + 192], xmm12
	movdqu [rsi + 208], xmm13
	movdqu [rsi + 224], xmm14
	movdqu [rsi + 240], xmm15
	mov rsp, [rip + saved_rsp]
	pop r15
	pop r14
	pop r13
	pop r12
	pop rbp
	pop rbx
	ret
.data
saved_rsp: .quad 0
saved_regs: .quad 0
saved_xmm: .quad 0
saved_tgt: .quad 0
tmp_rdi: .quad 0
.section .note.GNU-stack,"",@progbits
