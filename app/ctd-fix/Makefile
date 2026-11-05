CFLAGS = -mavx2 -O3 -masm=intel -g -DCTD_UNIT_TEST

ifeq ($(CTD_FIX),1)
    CFLAGS += -DCTD_FIX
endif

all: ctd_test
	objdump -D ctd_test | grep -B 2 -A 8 "ffe_instr>:"

ctd_test: ctd_test.c ctd.c asm.S
	gcc $(CFLAGS) ctd.c ctd_test.c asm.S -o ctd_test

clean:
	rm -Rf ctd_test
