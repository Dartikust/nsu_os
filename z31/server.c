#define _POSIX_C_SOURCE 200809L
#include <poll.h>

#include "server_socket.h"

static int receive_ready(struct pollfd *client)
{
    unsigned char buffer[BUFFER_SIZE];
    ssize_t count = read_retry(client->fd, buffer, sizeof buffer);
    if (count > 0)
        return print_uppercase(buffer, (size_t)count);

    if (count == -1) {
        if (would_block()) {
            if (!(client->revents & (POLLERR | POLLHUP | POLLNVAL)))
                return 0;
        } else {
            perror("read socket");
        }
    }
    close(client->fd);
    client->fd = -1;
    return 0;
}

static int serve(int listener)
{
    struct pollfd sockets[MAX_CLIENTS + 1];
    sockets[0] = (struct pollfd){listener, POLLIN, 0};
    for (int i = 1; i <= MAX_CLIENTS; ++i)
        sockets[i] = (struct pollfd){-1, POLLIN, 0};

    for (;;) {
        int free_slot = 0;
        for (int i = 1; i <= MAX_CLIENTS; ++i) {
            if (sockets[i].fd == -1) {
                free_slot = i;
                break;
            }
        }
        sockets[0].events = free_slot ? POLLIN : 0;
        if (poll(sockets, MAX_CLIENTS + 1, -1) == -1) {
            if (errno == EINTR)
                continue;
            perror("poll");
            return 1;
        }
        if (sockets[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            fputs("Listening socket failed\n", stderr);
            return 1;
        }

        /* Process one block per ready connection so active clients share the loop. */
        for (int i = 1; i <= MAX_CLIENTS; ++i) {
            if (sockets[i].revents != 0 && receive_ready(&sockets[i]) == -1)
                return 1;
        }

        if (free_slot && (sockets[0].revents & POLLIN)) {
            int fd = accept_retry(listener);
            if (fd == -1) {
                if (would_block() || errno == ECONNABORTED)
                    continue;
                perror("accept");
                return 1;
            }
            if (set_nonblocking(fd) == -1) {
                perror("fcntl client");
                close(fd);
                return 1;
            }
            sockets[free_slot].fd = fd;
        }
    }
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "Usage: %s [socket-path]\n", argv[0]);
        return 1;
    }

    int listener = open_listener(argc == 2 ? argv[1] : SOCKET_PATH, MAX_CLIENTS);
    if (listener == -1)
        return 1;
    if (set_nonblocking(listener) == -1) {
        perror("fcntl listener");
        close(listener);
        return 1;
    }
    int status = serve(listener);
    close(listener);
    return status;
}
