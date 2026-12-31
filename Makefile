QCC ?= qcc
CFLAGS ?= -Vgcc_ntox86_64 -Wall -g

PROGRAMS = source/pi source/priority_inversion source/qnx_sil_demo

all: $(PROGRAMS)

source/%: source/%.c
	$(QCC) $(CFLAGS) -o $@ $<

clean:
	rm -f $(PROGRAMS)
