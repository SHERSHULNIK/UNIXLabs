#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <utility>

#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

constexpr unsigned short port = 8080;
volatile sig_atomic_t received_sighup = 0;
volatile sig_atomic_t stop_requested = 0;

extern "C" void handle_signal(int signal_number) noexcept {
    if (signal_number == SIGHUP) {
        received_sighup = 1;
    } else {
        stop_requested = 1;
    }
}

int check(int result, const char* operation) {
    if (result == -1) {
        throw std::system_error(errno, std::generic_category(), operation);
    }
    return result;
}

class Socket {
public:
    explicit Socket(int descriptor = -1) : descriptor_(descriptor) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    ~Socket() {
        reset();
    }

    int get() const {
        return descriptor_;
    }

    int release() {
        return std::exchange(descriptor_, -1);
    }

    void reset(int descriptor = -1) {
        if (descriptor_ != -1) {
            ::close(descriptor_);
        }
        descriptor_ = descriptor;
    }

private:
    int descriptor_;
};

bool temporary_accept_error(int error) {
    switch (error) {
    case EINTR:
    case EAGAIN:
#if EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK:
#endif
    case ECONNABORTED:
    case ENETDOWN:
    case EPROTO:
    case ENOPROTOOPT:
    case EHOSTDOWN:
    case ENONET:
    case EHOSTUNREACH:
    case EOPNOTSUPP:
    case ENETUNREACH:
        return true;
    default:
        return false;
    }
}

void run_server(const sigset_t& wait_mask) {
    Socket server(check(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0),
                        "socket"));
    if (server.get() >= FD_SETSIZE) {
        throw std::runtime_error("Дескриптор сервера превышает предел FD_SETSIZE");
    }

    const int reuse_address = 1;
    check(::setsockopt(server.get(), SOL_SOCKET, SO_REUSEADDR,
                       &reuse_address, sizeof(reuse_address)), "setsockopt");

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);

    check(::bind(server.get(), reinterpret_cast<const sockaddr*>(&address),
                 sizeof(address)), "bind");
    check(::listen(server.get(), 16), "listen");

    Socket client;
    std::cout << "Сервер запущен. Порт " << port
              << ", PID " << ::getpid() << std::endl;

    for (;;) {
        if (received_sighup) {
            received_sighup = 0;
            std::cout << "Получен сигнал SIGHUP" << std::endl;
        }
        if (stop_requested) {
            std::cout << "Сервер завершает работу" << std::endl;
            return;
        }

        fd_set read_fds;
        FD_ZERO(&read_fds);
        FD_SET(server.get(), &read_fds);
        if (client.get() != -1) {
            FD_SET(client.get(), &read_fds);
        }
        const int max_fd = std::max(server.get(), client.get());

        const int ready = ::pselect(max_fd + 1, &read_fds, nullptr, nullptr,
                                    nullptr, &wait_mask);
        if (ready == -1) {
            if (errno == EINTR) {
                continue;
            }
            check(ready, "pselect");
        }
        if (received_sighup || stop_requested) {
            continue;
        }

        if (client.get() != -1 && FD_ISSET(client.get(), &read_fds)) {
            char buffer[4096];
            const ssize_t received = ::recv(client.get(), buffer, sizeof(buffer), 0);
            if (received > 0) {
                std::cout << "Получено байтов: " << received << std::endl;
            } else if (received == 0) {
                std::cout << "Клиент отключился" << std::endl;
                client.reset();
            } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                const int error = errno;
                std::cerr << "Ошибка recv: "
                          << std::error_code(error, std::generic_category()).message()
                          << std::endl;
                client.reset();
            }
        }

        if (FD_ISSET(server.get(), &read_fds)) {
            const int accepted_fd = ::accept4(server.get(), nullptr, nullptr,
                                              SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (accepted_fd == -1) {
                if (temporary_accept_error(errno)) {
                    continue;
                }
                check(accepted_fd, "accept4");
            }

            Socket incoming(accepted_fd);
            if (client.get() != -1 || accepted_fd >= FD_SETSIZE) {
                incoming.reset();
                std::cout << "Новое соединение закрыто" << std::endl;
            } else {
                client.reset(incoming.release());
                std::cout << "Новое соединение принято и оставлено открытым"
                          << std::endl;
            }
        }
    }
}

}

int main() {
    try {
        constexpr int signals[] = {SIGHUP, SIGINT, SIGTERM};
        sigset_t blocked_mask;
        check(::sigemptyset(&blocked_mask), "sigemptyset");
        for (int signal_number : signals) {
            check(::sigaddset(&blocked_mask, signal_number), "sigaddset");
        }

        sigset_t original_mask;
        check(::sigprocmask(SIG_BLOCK, &blocked_mask, &original_mask), "sigprocmask");

        struct sigaction action{};
        action.sa_handler = handle_signal;
        check(::sigemptyset(&action.sa_mask), "sigemptyset");
        for (int signal_number : signals) {
            check(::sigaction(signal_number, &action, nullptr), "sigaction");
        }

        sigset_t wait_mask = original_mask;
        for (int signal_number : signals) {
            check(::sigdelset(&wait_mask, signal_number), "sigdelset");
        }

        run_server(wait_mask);
        check(::sigprocmask(SIG_SETMASK, &original_mask, nullptr), "sigprocmask");
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "Ошибка: " << error.what() << std::endl;
        return EXIT_FAILURE;
    }
}
