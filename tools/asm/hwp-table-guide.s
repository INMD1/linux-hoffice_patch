# libCoreEngine.so (7fb38afc…), CHwpView::_DrawHandles + 0x154.
# The caller tests eax and already handles clipping, duplicate handles and drawing.
# RBX is the view being painted and R14 is the engine's current mouse handler.
    .text
    .globl table_guide
table_guide:
    mov 0xf98(%rbx), %eax       # Preserve the engine's normal handle-display policy.
    test %eax, %eax
    jne .Ldone
    test %r14, %r14
    je .Ldone

    # Only CHwpView::_OnPaint can add a guide. _DrawHandles is also used
    # when rendering to other devices. Its six pushes and 0x38-byte frame,
    # plus our call, put its caller's return address at rsp + 0x70.
    lea table_guide(%rip), %rcx
    lea (0x392398 - 0xbc8ad8)(%rcx), %rdx
    cmp %rdx, 0x70(%rsp)
    jne .Ldone

    mov (%r14), %rdx
    lea (0xbf0cb8 - 0xbc8ad8)(%rcx), %rsi  # CHwpMouseTableResizer vtable
    cmp %rsi, %rdx
    je .Lcell
    lea (0xbf1510 - 0xbc8ad8)(%rcx), %rsi  # CHwpMouseTableHandleResizer vtable
    cmp %rsi, %rdx
    jne .Ldone
    cmpl $0, 0x44(%r14)       # The handle resizer has a visible preview.
    jmp .Lactive
.Lcell:
    cmpl $0, 0x88(%r14)       # The cell resizer has a visible preview.
.Lactive:
    je .Ldone
    cmpq $0, 0x28(%r14)       # Drag drawing context is still attached.
    je .Ldone
    cmp %rbx, 8(%r14)         # Only the pane that owns the drag.
    sete %al
.Ldone:
    ret
