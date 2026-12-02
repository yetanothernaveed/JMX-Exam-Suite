// jmx.cpp - unprivileged CLI client.
//
// Usage:
//   jmx hello

#include "./salp/common.hpp"
#include "./lib/CLI11.hpp"
#include "./utils/response.hpp"
#include "./utils/terminalUI.hpp"

// Commands
#include "./commands/HelloCommand.hpp"
#include "./commands/StartCommand.hpp"
#include "./commands/EndCommand.hpp"
#include "./commands/GetCommand.hpp"
#include "./commands/SubmitCommand.hpp"

#include <cerrno>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace {

int connectToDaemon(const char* path, std::string& error) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        error = std::string("Could not create a socket: ") + std::strerror(errno);
        return -1;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        error = std::string("The daemon could not be reached at ") + path + ".";
        close(fd);
        return -1;
    }
    return fd;
}

void printResponse(const jmx::response::Response& response) {
    if (response.ok) {
        std::cout << jmx::ui::render(response, jmx::ui::detectOptions(STDOUT_FILENO));
    } else {
        std::cerr << jmx::ui::render(response, jmx::ui::detectOptions(STDERR_FILENO));
    }
}

} // namespace

int main(int argc, char** argv) {
    CLI::App app{"jmx - Seamless onsite coding exams"};
    app.require_subcommand(1);

    app.failure_message([](const CLI::App*, const CLI::Error& error) {
        const auto response = jmx::response::error(
            "Invalid command line",
            std::string(error.what()) + "\nRun 'jmx --help' for usage.");
        return jmx::ui::render(response, jmx::ui::detectOptions(STDERR_FILENO));
    });

    std::vector<std::unique_ptr<Command>> commands;
    commands.push_back(std::make_unique<HelloCommand>());
    commands.push_back(std::make_unique<StartCommand>());
    commands.push_back(std::make_unique<EndCommand>());
    commands.push_back(std::make_unique<GetCommand>());
    commands.push_back(std::make_unique<SubmitCommand>());

    for (auto& cmd : commands) {
        cmd->setup(app);
    }

    CLI11_PARSE(app, argc, argv);

    std::string payload;

    for (const auto& cmd : commands) {
        if (cmd->is_called()) {
            payload = cmd->serialize().dump();
            break;
        }
    }

    std::string connect_error;
    int fd = connectToDaemon(jmx::kSocketPath, connect_error);
    if (fd < 0) {
        printResponse(jmx::response::error(
            "Could not connect to the JMX daemon",
            connect_error + "\nIs the daemon running? Try: systemctl status jmxd"));
        return 1;
    }

    if (!jmx::sendMessage(fd, payload)) {
        close(fd);
        printResponse(jmx::response::error(
            "Could not send the command to the JMX daemon",
            "The connection was closed before the request was sent."));
        return 1;
    }

    std::string response;
    if (!jmx::recvMessage(fd, response) || response.empty()) {
        close(fd);
        printResponse(jmx::response::error(
            "No valid response from the JMX daemon",
            "The daemon closed the connection or sent a malformed reply."));
        return 1;
    }

    close(fd);

    const jmx::response::Response decoded = jmx::response::decode(response);
    printResponse(decoded);

    return decoded.ok ? 0 : 1;
}
