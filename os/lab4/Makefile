obj-m += tsulab.o
PWD := $(CURDIR)
export KBUILD_MODPOST_WARN := 1

all:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) modules

clean:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) clean