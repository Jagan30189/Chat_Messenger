CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -O2
THREADS = -pthread

.PHONY: all clean

all: chat_server chat_client

chat_server: server.c chat.h
	$(CC) $(CFLAGS) server.c -o chat_server

chat_client: client.c chat.h
	$(CC) $(CFLAGS) client.c -o chat_client $(THREADS)

clean:
	rm -f chat_server chat_client
