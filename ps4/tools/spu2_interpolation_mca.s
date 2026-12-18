# SPDX-License-Identifier: GPL-3.0-or-later
# Indexed sequence from the PS4 executable. Contiguous is a proposed non-wrapping path.
.intel_syntax noprefix
# LLVM-MCA-BEGIN indexed
mov edx, ecx
lea esi, [rcx + 1]
lea edi, [rcx + 2]
add ecx, 3
and edx, 31
and esi, 31
and edi, 31
and ecx, 31
vmovd xmm1, dword ptr [rbx + 4*rdx + 0x80]
vpmovsxwd xmm0, qword ptr [r8 + 8*rax]
vpinsrd xmm1, xmm1, dword ptr [rbx + 4*rsi + 0x80], 1
vpinsrd xmm1, xmm1, dword ptr [rbx + 4*rdi + 0x80], 2
vpinsrd xmm1, xmm1, dword ptr [rbx + 4*rcx + 0x80], 3
vpmulld xmm0, xmm1, xmm0
vpsrad xmm0, xmm0, 15
vphaddd xmm0, xmm0, xmm0
vphaddd xmm0, xmm0, xmm0
vmovd r12d, xmm0
# LLVM-MCA-END
# LLVM-MCA-BEGIN contiguous
and ecx, 31
cmp ecx, 28
ja wrap
vmovdqu xmm1, xmmword ptr [rbx + 4*rcx + 0x80]
vpmovsxwd xmm0, qword ptr [r8 + 8*rax]
vpmulld xmm0, xmm1, xmm0
vpsrad xmm0, xmm0, 15
vpsrldq xmm1, xmm0, 8
vpaddd xmm0, xmm0, xmm1
vpsrldq xmm1, xmm0, 4
vpaddd xmm0, xmm0, xmm1
vmovd r12d, xmm0
# LLVM-MCA-END
wrap:
# LLVM-MCA-BEGIN folded
and ecx, 31
cmp ecx, 28
ja wrap2
vpmovsxwd xmm0, qword ptr [r8 + 8*rax]
vpmulld xmm0, xmm0, xmmword ptr [rbx + 4*rcx + 0x80]
vpsrad xmm0, xmm0, 15
vphaddd xmm0, xmm0, xmm0
vphaddd xmm0, xmm0, xmm0
vmovd r12d, xmm0
# LLVM-MCA-END
wrap2:
