#ifndef LOGGER_HPP_INCLUDED
#define LOGGER_HPP_INCLUDED

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <memory>
#include <functional>
#include <vector>

namespace vkBasalt
{

    enum class LogLevel : uint32_t {
        Trace = 0,
        Debug = 1,
        Info  = 2,
        Warn  = 3,
        Error = 4,
        None  = 5,
    };

    class Logger
    {
    public:
        Logger();
        ~Logger();

        static void trace(const std::string& message);
        static void debug(const std::string& message);
        static void info(const std::string& message);
        static void warn(const std::string& message);
        static void err(const std::string& message);
        static void log(LogLevel level, const std::string& message);

        static LogLevel logLevel() { return s_instance.m_minLevel; }

        // Everything from debug up, whatever the log level is, for bug reports: nobody has to start the game again with
        // logging on. The start of the program and the newest lines are kept, at most 300 KB.
        struct Remembered
        {
            std::vector<std::string> problems; // the newest warnings and errors
            std::vector<std::string> start;
            uint64_t dropped = 0; // lines between start and recent
            std::vector<std::string> recent;
        };
        static Remembered remembered();

    private:
        static Logger& s_instance;

        const LogLevel m_minLevel;

        std::mutex m_mutex;

        std::unique_ptr<std::ostream, std::function<void(std::ostream*)>> m_outStream;

        struct Line
        {
            double seconds = 0.0; // since the program started
            LogLevel level = LogLevel::None;
            std::string text;
            uint32_t count = 1; // the same line several times in a row
        };
        static constexpr size_t kStartLines   = 150;
        static constexpr size_t kRecentLines  = 350;
        static constexpr size_t kProblemLines = 50;
        static constexpr size_t kLineLength   = 500;

        const std::chrono::steady_clock::time_point m_startTime = std::chrono::steady_clock::now();
        std::deque<Line> m_start;
        std::deque<Line> m_recent;
        std::deque<Line> m_problems;
        uint64_t m_dropped = 0;

        void remember(LogLevel level, const std::string& line);
        static std::string formatLine(const Line& line);

        void emitMsg(LogLevel level, const std::string& message);

        static LogLevel getMinLogLevel();

        static std::string getFileName();
    };

} // namespace vkBasalt

#endif // LOGGER_HPP_INCLUDED
