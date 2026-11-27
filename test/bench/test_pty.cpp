/*
 * Copyright 2026 Tom van Dijk
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */


#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "common/terminal.hpp"

namespace fs = std::filesystem;

static int failures = 0;

static void
check(const std::string& name, bool ok)
{
    if (!ok) {
        std::cerr << "FAIL [" << name << "]" << std::endl;
        failures++;
    }
}

/**
 * A program running on a pseudo terminal of 100 by 30.
 *
 * The program does not lead the session of the terminal: a keeper process does, runs the
 * program as its child, reports its exit status and keeps the terminal until the test has
 * read all output. When a session leader exits, the system revokes its terminal, and on FreeBSD
 * output that was not read yet, such as the last lines before the exit, can then be lost.
 */
class Session
{
public:
    Session(const std::string& program, const std::vector<std::string>& args, const std::string& directory)
    {
        master = posix_openpt(O_RDWR | O_NOCTTY);
        if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) throw std::runtime_error("cannot open a pseudo terminal");
        slave_name = ptsname(master);
        winsize size{};
        size.ws_col = 100;
        size.ws_row = 30;
        ioctl(master, TIOCSWINSZ, &size);
        // keep the slave open, to read its settings after the program ends
        slave = open(slave_name.c_str(), O_RDWR | O_NOCTTY);
        tcgetattr(slave, &before);

        // the keeper reports the exit code of the program on <status>, and exits when the test
        // writes a byte to <release>; the programs of later sessions must not inherit them
        int status[2], release[2];
        if (pipe(status) != 0 || pipe(release) != 0) throw std::runtime_error("cannot create pipes");
        for (const int fd : {status[0], status[1], release[0], release[1]}) fcntl(fd, F_SETFD, FD_CLOEXEC);

        pid = fork();
        if (pid == 0) {
            close(status[0]);
            close(release[1]);
            setsid();
            const int tty = open(slave_name.c_str(), O_RDWR);
            ioctl(tty, TIOCSCTTY, 0);
            dup2(tty, 0);
            dup2(tty, 1);
            dup2(tty, 2);
            int code = 126;
            if (chdir(directory.c_str()) == 0) {
                // the signals of the keyboard are for the program
                for (const int sig : {SIGINT, SIGQUIT, SIGTSTP}) signal(sig, SIG_IGN);
                const pid_t child = fork();
                if (child == 0) {
                    for (const int sig : {SIGINT, SIGQUIT, SIGTSTP}) signal(sig, SIG_DFL);
                    setenv("TERM", "xterm-256color", 1);
                    unsetenv("NO_COLOR");
                    std::vector<char*> argv;
                    argv.push_back(const_cast<char*>(program.c_str()));
                    for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
                    argv.push_back(nullptr);
                    execv(program.c_str(), argv.data());
                    _exit(127);
                }
                code = 127;
                int wstatus = 0;
                if (child > 0) {
                    while (waitpid(child, &wstatus, 0) < 0 && errno == EINTR) {}
                    code = WIFEXITED(wstatus) ? WEXITSTATUS(wstatus) : -1;
                }
            }
            if (write(status[1], &code, sizeof(code)) != (ssize_t)sizeof(code)) _exit(1);
            char byte;
            while (read(release[0], &byte, 1) < 0 && errno == EINTR) {}
            _exit(0);
        }
        close(status[1]);
        close(release[0]);
        status_fd = status[0];
        release_fd = release[1];
    }

    ~Session()
    {
        if (pid > 0 && !exited) {
            // the process group of the keeper: the keeper and the program
            if (kill(-pid, SIGKILL) != 0) kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
        }
        close(status_fd);
        close(release_fd);
        close(slave);
        close(master);
    }

    /** Read what the program wrote, for at most <seconds>. */
    void read_for(double seconds)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < end) {
            pollfd fd{master, POLLIN, 0};
            if (poll(&fd, 1, 20) <= 0) continue;
            char data[4096];
            const ssize_t n = read(master, data, sizeof(data));
            if (n <= 0) return; // the terminal is closed
            output.append(data, (size_t)n);
        }
    }

    /** Wait until the screen shows <text>; false after a timeout. */
    bool expect(const std::string& text, double seconds = 20)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < end) {
            if (ui::strip(output.substr(seen)).find(text) != std::string::npos) {
                seen = output.size();
                return true;
            }
            read_for(0.05);
        }
        std::cerr << "timeout waiting for \"" << text << "\"; screen:\n" << ui::strip(output.substr(seen)) << std::endl;
        return false;
    }

    void send(const std::string& keys)
    {
        if (write(master, keys.data(), keys.size()) != (ssize_t)keys.size()) throw std::runtime_error("cannot write to the pseudo terminal");
        read_for(0.1);
    }

    /**
     * Wait for the program to end and read all its output; its exit status, or -1 (also when
     * it did not end within <seconds>).
     */
    int finish(double seconds = 20)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < end) {
            read_for(0.05);
            pollfd fd{status_fd, POLLIN, 0};
            if (poll(&fd, 1, 0) <= 0) continue;
            int code = -1;
            if (read(status_fd, &code, sizeof(code)) != (ssize_t)sizeof(code)) code = -1;
            // the program has ended, so all its output is in the terminal, which the keeper
            // still holds: read until nothing is left
            for (pollfd out{master, POLLIN, 0}; poll(&out, 1, 100) > 0;) {
                char data[4096];
                const ssize_t n = read(master, data, sizeof(data));
                if (n <= 0) break;
                output.append(data, (size_t)n);
            }
            const char byte = 0;
            if (write(release_fd, &byte, 1) != 1) kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
            exited = true;
            return code;
        }
        return -1;
    }

    /** Whether the terminal settings are as before the program started. */
    bool restored()
    {
        termios after{};
        // the system may revoke the old descriptor when the program ends
        const int fd = open(slave_name.c_str(), O_RDWR | O_NOCTTY);
        const int r = tcgetattr(fd, &after);
        close(fd);
        const tcflag_t flags = ICANON | ECHO | ISIG;
        return r == 0 && (before.c_lflag & flags) == (after.c_lflag & flags);
    }

    std::string output;

private:
    int master = -1;
    int slave = -1;
    std::string slave_name;
    termios before{};
    int status_fd = -1;
    int release_fd = -1;
    pid_t pid = -1; // the keeper
    bool exited = false;
    size_t seen = 0;
};
int main(int argc, char** argv)
{
    if (argc != 4) return 2;
    try {
        const fs::path work = argv[3];
        Session session(argv[1], {"--knor", argv[2], "-i", "--repeat=4", "--warmup=0",
                                  "--min-solve-time=0", "--sort", "--jsonl=terminal.jsonl",
                                  "--exports=out", (work / "inputs/nested/terminal.hoa").string(),
                                  (work / "valid/nested/good.hoa").string()}, work.string());
        if (!session.expect("Knor benchmark setup", 5)) return 1;
        session.send(" \r");
        if (!session.expect("median symbolic solve", 5)) return 1;
        session.send("h");
        if (!session.expect("PAUSED", 5)) return 1;
        check("heatmap enabled", ui::strip(session.output).find("heatmap: per-input ranks") != std::string::npos);
        session.send(" ");
        if (!session.expect("Finished.", 5)) return 1;
        session.send("1\033[Ae");
        if (!session.expect("Saved out/", 5)) return 1;
        session.send("q");
        check("success", session.finish(5) == 0);
        check("restored terminal", session.restored());
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return failures ? 1 : 0;
}
