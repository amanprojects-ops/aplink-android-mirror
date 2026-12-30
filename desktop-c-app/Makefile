CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -O2
LDFLAGS = -lws2_32 -mwindows
TARGET  = TriadLinkDesktop.exe
SRC     = triadlink_desktop.c
HDR     = triadlink_transport.h

all: $(TARGET)

$(TARGET): $(SRC) $(HDR)
	$(CC) $(CFLAGS) $(SRC) -o $(TARGET) $(LDFLAGS)

clean:
	rm -f $(TARGET)
