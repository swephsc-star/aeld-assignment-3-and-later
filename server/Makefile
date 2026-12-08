CC     = $(CROSS_COMPILE)gcc
CFLAGS = -Wall -Wextra -g
TARGET = aesdsocket
SRC    = aesdsocket.c
LDFLAGS = -lpthread -lrt


.PHONY: all default clean

all default: $(TARGET)

$(TARGET): aesdsocket.c
	$(CC) $(CFLAGS) $(LDFLAGS) $< -o $@
	
clean:
	rm -f $(TARGET)
