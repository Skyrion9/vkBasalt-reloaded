#include "logger.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>

#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <ostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace vkBasalt
{

    Logger::Logger() : m_minLevel(getMinLogLevel())
    {
        if (m_minLevel != LogLevel::None) {
            std::string filename = getFileName();
            if (filename == "stderr") {
                m_outStream =
                    std::unique_ptr<std::ostream, std::function<void(std::ostream*)>>(&std::cerr, [](std::ostream*) {});
            } else if (filename == "stdout") {
                m_outStream =
                    std::unique_ptr<std::ostream, std::function<void(std::ostream*)>>(&std::cout, [](std::ostream*) {});
            } else {
                m_outStream = std::unique_ptr<std::ostream, std::function<void(std::ostream*)>>(
                    new std::ofstream(filename), [](std::ostream* os) { delete os; });
                // Every line at once: after a crash the last ones are the interesting ones, and nothing closes the file
                *m_outStream << std::unitbuf;
            }
        }
    }

    Logger::~Logger() = default;

    void Logger::trace(const std::string& message)
    {
        s_instance.emitMsg(LogLevel::Trace, message);
    }

    void Logger::debug(const std::string& message)
    {
        s_instance.emitMsg(LogLevel::Debug, message);
    }

    void Logger::info(const std::string& message)
    {
        s_instance.emitMsg(LogLevel::Info, message);
    }

    void Logger::warn(const std::string& message)
    {
        s_instance.emitMsg(LogLevel::Warn, message);
    }

    void Logger::err(const std::string& message)
    {
        s_instance.emitMsg(LogLevel::Error, message);
    }

    void Logger::log(LogLevel level, const std::string& message)
    {
        s_instance.emitMsg(level, message);
    }

    void Logger::remember(LogLevel level, const std::string& line)
    {
        // Trace has lines for every function the game asks for, they would push out everything else
        if (level < LogLevel::Debug || level >= LogLevel::None) return;
        // The overlay logs these for every frame it is open
        if (line.starts_with("processFrame ") || line.starts_with("ImGui DrawData ")) return;
        // Comes every 300 frames for as long as the game runs. A bug report has the times anyway.
        if (line.starts_with("Effect timing: ")) return;

        const std::chrono::duration<double> age = std::chrono::steady_clock::now() - m_startTime;
        const Line entry{.seconds = age.count(), .level = level, .text = line.substr(0, kLineLength)};
        // Returns false when it only counted a repeated line
        const auto add = [&](std::deque<Line>& lines) {
            if (!lines.empty() && lines.back().level == level && lines.back().text == entry.text) {
                lines.back().count++;
                return false;
            }
            // Where the pointer is comes every 60 frames, only the newest place of a row of them matters
            for (const char* pointer : {"X11 pointer: ", "Wayland pointer: "}) {
                if (!lines.empty() && entry.text.starts_with(pointer) && lines.back().text.starts_with(pointer)) {
                    const uint32_t count = lines.back().count + 1;
                    lines.back()         = entry;
                    lines.back().count   = count;
                    return false;
                }
            }
            lines.push_back(entry);
            return true;
        };

        if (level >= LogLevel::Warn && add(m_problems) && m_problems.size() > kProblemLines) m_problems.pop_front();
        if (m_recent.empty() && m_start.size() < kStartLines) {
            add(m_start);
        } else if (add(m_recent) && m_recent.size() > kRecentLines) {
            m_dropped += m_recent.front().count;
            m_recent.pop_front();
        }
    }

    std::string Logger::formatLine(const Line& line)
    {
        static constexpr std::array<const char*, 5> s_names = {{"trace", "debug", "info", "WARN", "ERROR"}};
        std::array<char, 32> front{};
        std::snprintf(
            front.data(), front.size(), "%9.3f %-5s ", line.seconds, s_names.at(static_cast<uint32_t>(line.level)));
        return front.data() + line.text + (line.count > 1 ? "  (" + std::to_string(line.count) + " times)" : "");
    }

    Logger::Remembered Logger::remembered()
    {
        std::scoped_lock lock(s_instance.m_mutex);
        const auto format = [](const std::deque<Line>& lines) {
            std::vector<std::string> result;
            result.reserve(lines.size());
            std::ranges::transform(lines, std::back_inserter(result), formatLine);
            return result;
        };
        return {
            .problems = format(s_instance.m_problems),
            .start    = format(s_instance.m_start),
            .dropped  = s_instance.m_dropped,
            .recent   = format(s_instance.m_recent)};
    }

    void Logger::emitMsg(LogLevel level, const std::string& message)
    {
        if (level < m_minLevel && level < LogLevel::Debug) return;

        std::scoped_lock lock(m_mutex);
        {
            std::istringstream lines(message);
            for (std::string line; std::getline(lines, line);)
                remember(level, line);
        }
        if (level < m_minLevel) return;

        static constexpr std::array<const char*, 5> s_prefixes = {
            {"vkBasalt trace: ", "vkBasalt debug: ", "vkBasalt info:  ", "vkBasalt warn:  ", "vkBasalt err:   "}};
        const char* prefix = s_prefixes.at(static_cast<uint32_t>(level));

        // Fast path when no newline in message
        if (message.find('\n') == std::string::npos) {
            *m_outStream << prefix << message << '\n';
            return;
        }

        // Slow path when multiline message
        std::stringstream stream(message);
        std::string line;
        while (std::getline(stream, line, '\n')) {
            *m_outStream << prefix << line << '\n';
        }
    }

    LogLevel Logger::getMinLogLevel()
    {
        const std::array<std::pair<const char*, LogLevel>, 6> logLevels = {{
            {"trace", LogLevel::Trace},
            {"debug", LogLevel::Debug},
            {"info", LogLevel::Info},
            {"warn", LogLevel::Warn},
            {"error", LogLevel::Error},
            {"none", LogLevel::None},
        }};

        const char* envVar = getenv("VKBASALT_LOG_LEVEL");

        const std::string logLevelStr = envVar ? envVar : "";

        for (const auto& pair : logLevels) {
            if (logLevelStr == pair.first) return pair.second;
        }

        return LogLevel::Info;
    }

    std::string Logger::getFileName()
    {
        const char* envVar = getenv("VKBASALT_LOG_FILE");

        std::string filename = envVar ? envVar : "";

        if (filename.empty()) {
            filename = "stderr";
        }

        return filename;
    }

} // namespace vkBasalt
