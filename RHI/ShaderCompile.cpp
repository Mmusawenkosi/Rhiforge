// SPDX-License-Identifier: Apache-2.0
#include "RHI/ShaderCompile.hpp"
#include "RHI/Env.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "RHI/Error.hpp"
#include "RHI/Log.hpp"

#if defined(_WIN32)
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
#else
    #include <cerrno>
    #include <sys/wait.h>
    #include <unistd.h>
#endif

namespace rhi::shaderc {
    namespace {
        std::string DefaultPython() {
#if defined(_WIN32)
            return "python";
#else
            return "python3";
#endif
        }

        std::string EnvOr(const char* name, const std::string& fallback) {
            const auto value = rhi::detail::EnvValue(name);
            return value && !value->empty() ? *value : fallback;
        }

        std::filesystem::path MakeTempPath() {
            static uint32_t counter = 0;
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count() & 0xFFFFFFu;
            return std::filesystem::temp_directory_path() /
                   ("rhi_shaderc_" + std::to_string(stamp) + "_" + std::to_string(counter++) + ".rshader");
        }
    }

    const char* TargetName(Target target) noexcept {
        switch (target) {
            case Target::Spirv: return "spirv";
            case Target::Hlsl: return "hlsl";
            case Target::Wgsl: return "wgsl";
            case Target::Glsl330: return "glsl330";
            case Target::Glsl300es: return "glsl300es";
        }
        return "?";
    }

    namespace detail {
        // One argument, quoted by the rules the Microsoft C runtime uses to split a command line:
        // backslashes are literal except before a quote, where each must be doubled.
        std::string QuoteWindowsArg(const std::string& arg) {
            std::string out = "\"";
            size_t backslashes = 0;
            for (const char c : arg) {
                if (c == '\\') {
                    ++backslashes;
                    continue;
                }
                out.append(c == '"' ? backslashes * 2 + 1 : backslashes, '\\');
                out += c;
                backslashes = 0;
            }
            out.append(backslashes * 2, '\\'); // these sit before the closing quote
            return out + "\"";
        }
    }

    namespace {
        // Runs args[0] with the rest as its arguments, with NO shell in between, so nothing in a path or a
        // define is ever interpreted. stdout and stderr are collected together.
        bool RunProcess(const std::vector<std::string>& args, std::string& output, int& exitCode) {
#if defined(_WIN32)
            // Windows runs batch files through cmd.exe, which would parse the arguments again.
            std::string program = args.front();
            for (char& c : program) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
            if (program.ends_with(".bat") || program.ends_with(".cmd")) {
                output = "refusing to run a batch file as the Python interpreter: " + args.front();
                return false;
            }
            std::string command;
            for (const std::string& arg : args) {
                if (!command.empty()) command += ' ';
                command += detail::QuoteWindowsArg(arg);
            }

            SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
            HANDLE readEnd = nullptr, writeEnd = nullptr;
            if (!CreatePipe(&readEnd, &writeEnd, &inherit, 0)) return false;
            SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
            STARTUPINFOA startup{};
            startup.cb = sizeof(startup);
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
            startup.hStdOutput = writeEnd;
            startup.hStdError = writeEnd;
            PROCESS_INFORMATION process{};
            const BOOL started = CreateProcessA(nullptr, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                                                &startup, &process);
            CloseHandle(writeEnd); // the child holds its own copy; keeping ours would block the read for ever
            if (!started) {
                CloseHandle(readEnd);
                return false;
            }
            char buffer[512];
            DWORD got = 0;
            while (ReadFile(readEnd, buffer, sizeof(buffer), &got, nullptr) && got > 0) output.append(buffer, got);
            CloseHandle(readEnd);
            WaitForSingleObject(process.hProcess, INFINITE);
            DWORD code = 1;
            GetExitCodeProcess(process.hProcess, &code);
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            exitCode = static_cast<int>(code);
            return true;
#else
            // Built before fork: the child may not allocate.
            std::vector<char*> argv;
            argv.reserve(args.size() + 1);
            for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
            argv.push_back(nullptr);
            int fds[2];
            if (pipe(fds) != 0) return false;
            const pid_t child = fork();
            if (child < 0) {
                close(fds[0]);
                close(fds[1]);
                return false;
            }
            if (child == 0) {
                dup2(fds[1], STDOUT_FILENO);
                dup2(fds[1], STDERR_FILENO);
                close(fds[0]);
                close(fds[1]);
                execvp(argv[0], argv.data());
                _exit(127); // could not start the program
            }
            close(fds[1]);
            char buffer[512];
            for (;;) {
                const ssize_t got = read(fds[0], buffer, sizeof(buffer));
                if (got > 0) output.append(buffer, static_cast<size_t>(got));
                else if (got == 0 || errno != EINTR) break;
            }
            close(fds[0]);
            int status = 0;
            while (waitpid(child, &status, 0) < 0) {
                if (errno != EINTR) return false;
            }
            exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            return true;
#endif
        }

    }

    namespace detail {
        bool RunShadercTool(const CompileRequest& request, const std::string& outputTempPath,
                            std::string& error) {
            const std::string python = !request.pythonPath.empty()
                                           ? request.pythonPath
                                           : EnvOr("TITAN_RHI_PYTHON", DefaultPython());
            const std::string shaderc = !request.shadercPyPath.empty()
                                            ? request.shadercPyPath
                                            : EnvOr("TITAN_RHI_SHADERC_PY", "rhi_shaderc.py");
            std::vector<std::string> args = {python, shaderc, request.sourcePath, "-o", outputTempPath,
                                             "--vert", request.vertEntry, "--frag", request.fragEntry};
            for (const std::string& define : request.defines) args.insert(args.end(), {"-D", define});
            for (const std::string& include : request.includes) args.insert(args.end(), {"-I", include});
            if (!request.slangcPath.empty()) {
                args.insert(args.end(), {"--slangc", request.slangcPath});
            } else if (const auto slangc = rhi::detail::EnvValue("TITAN_SLANGC"); slangc && !slangc->empty()) {
                args.insert(args.end(), {"--slangc", *slangc});
            }
            if (!request.spirvCrossPath.empty()) {
                args.insert(args.end(), {"--spirv-cross", request.spirvCrossPath});
            } else if (const auto cross = rhi::detail::EnvValue("TITAN_SPIRV_CROSS"); cross && !cross->empty()) {
                args.insert(args.end(), {"--spirv-cross", *cross});
            }

            std::string output;
            int status = 0;
            if (!RunProcess(args, output, status)) {
                error = output.empty() ? "cannot run the shader compiler: " + python : output;
                return false;
            }
            if (status != 0) {
                error = output.empty() ? ("rhi_shaderc failed (" + std::to_string(status) + ")") : output;
                return false;
            }
            return true;
        }
    }

    CompileOutput Compile(const CompileRequest& request) {
        CompileOutput out;
        const std::filesystem::path temp = MakeTempPath();
        struct Cleanup {
            const std::filesystem::path& path;
            ~Cleanup() { std::error_code ignored; std::filesystem::remove(path, ignored); }
        } cleanup{temp};

        std::string error;
        if (!detail::RunShadercTool(request, temp.string(), error)) {
            out.error = error;
            RHI_LOG_ERROR("RHI shaderc: {}", out.error);
            return out;
        }
        std::ifstream file(temp, std::ios::binary | std::ios::ate);
        if (!file) {
            out.error = "the compiler reported success but wrote no pack";
            return out;
        }
        const std::streamoff size = file.tellg();
        file.seekg(0);
        out.packBytes.resize(static_cast<size_t>(size));
        if (size > 0 && !file.read(reinterpret_cast<char*>(out.packBytes.data()), size)) {
            out.error = "short read on the compiler's output";
            return out;
        }
        try {
            out.pack = ShaderPack::Parse(out.packBytes);
        } catch (const Error& e) {
            out.error = std::string("the compiler's pack failed to parse: ") + e.what();
            out.packBytes.clear();
            return out;
        }
        out.ok = true;
        return out;
    }
}
