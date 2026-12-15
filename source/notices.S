    .section .rodata.runtime_licenses,"a",%progbits
    .global runtime_licenses
runtime_licenses:
    .incbin "vendor/OpenVIII-LICENSE"
    .byte 10, 10
    .incbin "vendor/LICENSE"
    .byte 0
