#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#define __EXTENSIONS__ 1
#include <aio.h>
#include <sys/file.h>

#include "server_socket.h"

#ifdef O_ASYNC
#define ASYNC_FLAG O_ASYNC
#else
#define ASYNC_FLAG FASYNC
#endif

struct client {
    int fd;
    struct aiocb request;
    unsigned char buffer[BUFFER_SIZE];
};

static struct client clients[MAX_CLIENTS];

static int start_read(struct client *client)
{
    memset(&client->request, 0, sizeof client->request);
    client->request.aio_fildes = client->fd;
    client->request.aio_buf = client->buffer;
    client->request.aio_nbytes = sizeof client->buffer;
    client->request.aio_sigevent.sigev_notify = SIGEV_SIGNAL;
    client->request.aio_sigevent.sigev_signo = SIGRTMIN;
    if (aio_read(&client->request) == -1) {
        perror("aio_read");
        return -1;
    }
    return 0;
}

static int accept_ready(int listener)
{
    for (int i = 0; i < MAX_CLIENTS; ++i) {
        if (clients[i].fd != -1)
            continue;

        int fd = accept_retry(listener);
        if (fd == -1) {
            if (would_block())
                return 0;
            if (errno == ECONNABORTED) {
                --i;
                continue;
            }
            perror("accept");
            return -1;
        }

        /* Some systems inherit the listener's flags on accept. */
        int flags = fcntl(fd, F_GETFL);
        if (flags == -1 || fcntl(fd, F_SETFL, flags & ~(O_NONBLOCK | ASYNC_FLAG)) == -1) {
            perror("fcntl client");
            close(fd);
            return -1;
        }
        clients[i].fd = fd;
        if (start_read(&clients[i]) == -1)
            return -1;
    }
    return 0;
}

static int read_completed(struct client *client)
{
    int error = aio_error(&client->request);
    if (error == EINPROGRESS)
        return 0;
    if (error == -1) {
        perror("aio_error");
        return -1;
    }

    ssize_t count = aio_return(&client->request);
    if (error == EINTR)
        return start_read(client);
    if (error != 0 || count == -1) {
        if (error != 0)
            errno = error;
        perror("asynchronous socket read");
    } else if (count > 0) {
        if (print_uppercase(client->buffer, (size_t)count) == -1)
            return -1;
        return start_read(client);
    }

    close(client->fd);
    client->fd = -1;
    return 0;
}

static int serve(int listener, const sigset_t *events)
{
    for (int i = 0; i < MAX_CLIENTS; ++i)
        clients[i].fd = -1;

    for (;;) {
        /* Check the backlog at startup and after reads that may free slots. */
        if (accept_ready(listener) == -1)
            return 1;

        int event;
        int error = sigwait(events, &event);
        if (error != 0) {
            errno = error;
            perror("sigwait");
            return 1;
        }
        if (event == SIGIO)
            continue;

        for (int i = 0; i < MAX_CLIENTS; ++i) {
            if (clients[i].fd != -1 && read_completed(&clients[i]) == -1)
                return 1;
        }
    }
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "Usage: %s [socket-path]\n", argv[0]);
        return 1;
    }

    sigset_t events;
    sigemptyset(&events);
    sigaddset(&events, SIGIO);
    sigaddset(&events, SIGRTMIN);
    if (sigprocmask(SIG_BLOCK, &events, NULL) == -1) {
        perror("sigprocmask");
        return 1;
    }

#ifdef __GLIBC__
    /* A pending socket read may occupy a worker even for an idle client. */
    struct aioinit config = {
        .aio_threads = MAX_CLIENTS,
        .aio_num = MAX_CLIENTS,
        .aio_idle_time = 1
    };
    aio_init(&config);
#endif

    int listener = open_listener(argc == 2 ? argv[1] : SOCKET_PATH, MAX_CLIENTS);
    if (listener == -1)
        return 1;

    int flags = fcntl(listener, F_GETFL);
    if (flags == -1 || fcntl(listener, F_SETOWN, getpid()) == -1 ||
        fcntl(listener, F_SETFL, flags | O_NONBLOCK | ASYNC_FLAG) == -1) {
        perror("fcntl listener");
        close(listener);
        return 1;
    }
    int status = serve(listener, &events);
    close(listener);
    return status;
}
