KERNEL_PATH ?= /lib/modules/$(shell uname -r)/build
PWD := $(CURDIR)

g_ipod_hid-y := ipod_hid.o
g_ipod_audio-y := ipod_audio.o
g_ipod_gadget-y := ipod_gadget.o

obj-m += g_ipod_hid.o g_ipod_audio.o g_ipod_gadget.o

# make IPOD_DEBUG=1 logs every control request
ccflags-y += -Wno-unused-variable -Wno-unused-function
ccflags-y += -I$(src)

ifeq ($(IPOD_DEBUG),1)
ccflags-y += -DDEBUG -DVERBOSE_DEBUG
endif

all:
	$(MAKE) -C $(KERNEL_PATH) M=$(PWD) modules

clean:
	$(MAKE) -C $(KERNEL_PATH) M=$(PWD) clean
