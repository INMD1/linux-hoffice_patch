    .intel_syntax noprefix
    .text
    .globl f
# libhsp.so 0x169fe0: QByteArray *dc_image_hash(QByteArray *out, HspImage *img)
# 원본은 img+0x18 QImage 전체의 MD5 hex 문자열. GetDC/ReleaseDC에서 "그리는 동안 픽셀이
# 바뀌었는가" 비교에만 쓰이므로 hash4(0x1f4960)의 8바이트 값으로 대체한다.
f:
    push rbp
    push rbx
    push r12
    mov rbp, rdi
    lea rbx, [rsi+0x18]
    sub rsp, 0x10
    mov rdi, rbx
    .byte 0xe8
    .long 0xdd2b0 - (0x169fe0 + (1f - f))   # QImage::bits() const
1:
    mov r12, rax
    mov rdi, rbx
    .byte 0xe8
    .long 0xdd2c0 - (0x169fe0 + (2f - f))   # QImage::sizeInBytes() const
2:
    mov rdi, r12
    mov rsi, rax
    .byte 0xe8
    .long 0x1f4960 - (0x169fe0 + (3f - f))  # hash4
3:
    mov [rsp], rax
    mov rsi, rsp
    mov edx, 8
    mov rdi, rbp
    .byte 0xe8
    .long 0xdc660 - (0x169fe0 + (4f - f))   # QByteArray::QByteArray(const char*, int)
4:
    add rsp, 0x10
    mov rax, rbp
    pop r12
    pop rbx
    pop rbp
    ret
