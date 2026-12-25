.section .rodata
.global ca_pem, ca_pem_end, page_html, page_html_end, covers_ini
.balign 16
ca_pem: .incbin "cacert.pem"
ca_pem_end: .byte 0
.balign 16
page_html: .incbin "page.html"
page_html_end: .byte 0
.balign 16
covers_ini: .incbin "covers.ini"
.byte 0
#ifdef __linux__
.section .note.GNU-stack,"",@progbits
#endif
