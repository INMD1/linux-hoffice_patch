    .intel_syntax noprefix
    .text
    .globl hash4
# libhsp.so 0x1f4960 (첫 PT_LOAD 끝의 빈 영역, 세그먼트 크기를 늘려 포함시킴)
# uint64_t hash4(const void *p /*rdi*/, size_t n /*rsi*/) — 리프 함수, 스택 미사용
# 4개 독립 레인 h = (h ^ w) * K 로 곱셈 지연을 숨겨 메모리 대역폭 수준으로 처리한다.
# 각 단계와 마지막 결합이 각 입력 워드에 대해 전단사라 워드 하나만 달라도 결과가 다르다.
hash4:
    mov rcx, rsi
    shr rcx, 5                   # 32바이트 블록 수
    mov r8, rsi
    mov r9, rsi
    mov r10, rsi
    mov r11, rsi
    mov edx, 0x9e3779b1          # K (홀수)
    jrcxz 2f
1:
    xor r8, [rdi]
    imul r8, rdx
    xor r9, [rdi+8]
    imul r9, rdx
    xor r10, [rdi+16]
    imul r10, rdx
    xor r11, [rdi+24]
    imul r11, rdx
    add rdi, 32
    dec rcx
    jnz 1b
2:
    mov ecx, esi
    and ecx, 31
    shr ecx, 3                   # 남은 8바이트 워드
    jrcxz 4f
3:
    xor r8, [rdi]
    imul r8, rdx
    add rdi, 8
    dec ecx
    jnz 3b
4:
    mov eax, esi
    and eax, 7                   # 8바이트 미만 꼬리
    jz 5f
    cmp rsi, 8
    jb 5f
    xor r8, [rdi+rax-8]          # 마지막 8바이트(겹쳐 읽기, 범위 안)
    imul r8, rdx
5:
    mov rax, r8
    imul rax, rdx
    xor rax, r9
    imul rax, rdx
    xor rax, r10
    imul rax, rdx
    xor rax, r11
    ret
