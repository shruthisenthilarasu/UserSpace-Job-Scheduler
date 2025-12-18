CC = gcc
CFLAGS = -Wall -Wextra -std=c11 -pedantic
TARGET = scheduler
SOURCE = scheduler.c

.PHONY: all clean debug

all: $(TARGET)

$(TARGET): $(SOURCE)
	$(CC) $(CFLAGS) -o $(TARGET) $(SOURCE)

debug: $(SOURCE)
	$(CC) $(CFLAGS) -DDEBUG=1 -o $(TARGET) $(SOURCE)

clean:
	rm -f $(TARGET)

install: $(TARGET)
	cp $(TARGET) /usr/local/bin/

