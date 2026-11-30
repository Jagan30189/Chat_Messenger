CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -O2
CRYPTO_LIBS = -lcrypto
THREAD_LIBS = -pthread

all: chat_server chat_client

chat_server: server.c security.c security.h chat.h
	$(CC) $(CFLAGS) server.c security.c -o chat_server $(CRYPTO_LIBS)

chat_client: client.c chat.h
	$(CC) $(CFLAGS) client.c -o chat_client $(THREAD_LIBS)

clean:
	rm -f chat_server chat_client

.PHONY: all clean
