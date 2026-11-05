# CTD fix

§3.1. `ctd_cselect_mitigation_rip.patch` fixes the zero-step oracle (upstream in SDK 2.25).
`ctd_shift.patch` fixes the cross-page shift in the CTD; test with `make` / `CTD_FIX=1 make` and `./ctd_test`:

```
jo@librem:~/Documents/ctd-exploit/ctd-fix$ make clean all && ./ctd_test
rm -Rf ctd_test
gcc -mavx2 -O3 -masm=intel -g -DCTD_UNIT_TEST ctd.c ctd_test.c asm.S -o ctd_test
objdump -D ctd_test | grep -B 2 -A 8 "ffe_instr>:"
    6ffd:	aa                   	stos   %al,%es:(%rdi)

0000000000006ffe <ffe_instr>:
    6ffe:	41 89            	mov    %ecx,0x3c(%r8)

0000000000007000 <ffe_page_end>:
    7000:	48 3c              	rex.W cmp $0xbb,%al

0000000000007002 <ffe_instr_end>:
    7002:	bb bb bb bb bb       	mov    $0xbbbbbbbb,%ebx
    7007:	bb bb bb bb bb       	mov    $0xbbbbbbbb,%ebx
RIP @0x5640f7f39ffe -> 0xbbbbbbbb3c488941
instr_data       : aaaaaaaaaaaaaaaaaaaaaaaaaaaa4189
instr_data << 14 : 0080aaaaaaaaaaaa0080aaaaaaaaaa6a
rv = 2; ans=deadbef075a96568
jo@librem:~/Documents/ctd-exploit/ctd-fix$ CTD_FIX=1 make clean all && ./ctd_test
rm -Rf ctd_test
gcc -mavx2 -O3 -masm=intel -g -DCTD_UNIT_TEST -DCTD_FIX ctd.c ctd_test.c asm.S -o ctd_test
objdump -D ctd_test | grep -B 2 -A 8 "ffe_instr>:"
    6ffd:	aa                   	stos   %al,%es:(%rdi)

0000000000006ffe <ffe_instr>:
    6ffe:	41 89            	mov    %ecx,0x3c(%r8)

0000000000007000 <ffe_page_end>:
    7000:	48 3c              	rex.W cmp $0xbb,%al

0000000000007002 <ffe_instr_end>:
    7002:	bb bb bb bb bb       	mov    $0xbbbbbbbb,%ebx
    7007:	bb bb bb bb bb       	mov    $0xbbbbbbbb,%ebx
RIP @0x5616c355cffe -> 0xbbbbbbbb3c488941
instr_data       : aaaaaaaaaaaaaaaaaaaaaaaaaaaa4189
instr_data << 14 : 41890000000000000000000000000000
rv = 2; ans=123456789abcdef
```
