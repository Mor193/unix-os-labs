#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

volatile sig_atomic_t was_sighup = 0;

static void sighup_handler(int)
{
    was_sighup = 1;
}

int main()
{
    int port = 8080;
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd == -1) {
        std::perror("socket");
        return EXIT_FAILURE;
    }

    int opt = 1;
    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == -1) {
        std::perror("setsockopt");
        close(server_fd);
        return EXIT_FAILURE;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);

    if (bind(server_fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == -1) {
        std::perror("bind");
        close(server_fd);
        return EXIT_FAILURE;
    }

    if (listen(server_fd, 16) == -1) {
        std::perror("listen");
        close(server_fd);
        return EXIT_FAILURE;
    }

    struct sigaction action{};
    action.sa_handler = sighup_handler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;

    if (sigaction(SIGHUP, &action, nullptr) == -1) {
        std::perror("sigaction");
        close(server_fd);
        return EXIT_FAILURE;
    }

    sigset_t blocked_mask;
    sigset_t original_mask;
    sigemptyset(&blocked_mask);
    sigaddset(&blocked_mask, SIGHUP);

    if (sigprocmask(SIG_BLOCK, &blocked_mask, &original_mask) == -1) {
        std::perror("sigprocmask");
        close(server_fd);
        return EXIT_FAILURE;
    }

    std::cout << "Server started on port " << port << " (PID: " << getpid() << ")" << std::endl;

    int client_fd = -1;
    char buffer[1024];

    while (true) {
        if (was_sighup) {
            std::cout << "SIGHUP received" << std::endl;
            was_sighup = 0;
        }

        fd_set read_fds;
        FD_ZERO(&read_fds);
        FD_SET(server_fd, &read_fds);
        if (client_fd != -1) {
            FD_SET(client_fd, &read_fds);
        }

        int max_fd = server_fd;
        if (client_fd > max_fd) {
            max_fd = client_fd;
        }

        int ready = pselect(max_fd + 1, &read_fds, nullptr, nullptr, nullptr, &original_mask);
        if (ready == -1) {
            if (errno == EINTR) {
                if (was_sighup) {
                    std::cout << "SIGHUP received" << std::endl;
                    was_sighup = 0;
                }
                continue;
            }
            std::perror("pselect");
            break;
        }

        if (was_sighup) {
            std::cout << "SIGHUP received" << std::endl;
            was_sighup = 0;
        }

        int active_client_fd = client_fd;

        if (FD_ISSET(server_fd, &read_fds)) {
            int new_fd = accept(server_fd, nullptr, nullptr);
            if (new_fd == -1) {
                std::perror("accept");
            } else {
                std::cout << "New connection" << std::endl;
                if (client_fd == -1) {
                    client_fd = new_fd;
                } else {
                    close(new_fd);
                }
            }
        }

        if (active_client_fd != -1 && FD_ISSET(active_client_fd, &read_fds)) {
            ssize_t received = recv(active_client_fd, buffer, sizeof(buffer), 0);
            if (received > 0) {
                std::cout << "Received " << received << " bytes" << std::endl;
            } else if (received == 0) {
                std::cout << "Connection closed" << std::endl;
                close(active_client_fd);
                client_fd = -1;
            } else {
                std::perror("recv");
                close(active_client_fd);
                client_fd = -1;
            }
        }
    }

    if (client_fd != -1) {
        close(client_fd);
    }
    close(server_fd);
    sigprocmask(SIG_SETMASK, &original_mask, nullptr);

    return EXIT_SUCCESS;
}