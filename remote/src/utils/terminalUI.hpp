#pragma once

// terminalUI.hpp - renders jmx response envelopes for the terminal.
//
// Design goals:
//  - Green/red/amber dot for the outcome, with an optional short notice tone.
//  - A compact "minimal panel": status line, thin rule, aligned fields, body.
//  - ANSI colours only on a TTY (or FORCE_COLOR), never when NO_COLOR is set.
//  - Word-wrapped prose that keeps preformatted detail blocks (judge tables)
//    exactly as the server produced them.

#include "response.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <sys/ioctl.h>
#include <unistd.h>

namespace jmx::ui {

struct RenderOptions {
    bool color = false;
    unsigned width = 80;
};

inline bool detectColor(int fd = STDOUT_FILENO) {
    if (const char* force = std::getenv("FORCE_COLOR")) {
        if (*force != '\0' && std::strcmp(force, "0") != 0) {
            return true;
        }
    }
    if (std::getenv("NO_COLOR") != nullptr) {
        return false;
    }
    if (const char* term = std::getenv("TERM")) {
        if (std::strcmp(term, "dumb") == 0) {
            return false;
        }
    }
    return ::isatty(fd) != 0;
}

inline unsigned detectWidth(int fd = STDOUT_FILENO) {
    struct winsize window {};
    if (::ioctl(fd, TIOCGWINSZ, &window) == 0 && window.ws_col > 0) {
        return window.ws_col;
    }
    if (const char* columns = std::getenv("COLUMNS")) {
        const int value = std::atoi(columns);
        if (value > 0) {
            return static_cast<unsigned>(value);
        }
    }
    return 80;
}

inline RenderOptions detectOptions(int fd = STDOUT_FILENO) {
    return RenderOptions{detectColor(fd), detectWidth(fd)};
}

namespace detail {

inline constexpr const char* kReset = "\033[0m";
inline constexpr const char* kDim = "\033[2m";
inline constexpr const char* kRed = "\033[31m";
inline constexpr const char* kGreen = "\033[32m";
inline constexpr const char* kYellow = "\033[33m";

inline const char* toneColor(jmx::response::Tone tone) {
    switch (tone) {
        case jmx::response::Tone::Positive: return kGreen;
        case jmx::response::Tone::Negative: return kRed;
        case jmx::response::Tone::Notice: return kYellow;
    }
    return kGreen;
}

// Count UTF-8 code points rather than bytes so multi-byte names and the dot
// glyph do not make wrapped lines look shorter than they are.
inline std::size_t displayWidth(std::string_view text) {
    std::size_t width = 0;
    for (unsigned char byte : text) {
        if ((byte & 0xC0) != 0x80) {
            ++width;
        }
    }
    return width;
}

inline std::string repeat(const char* unit, std::size_t count) {
    std::string out;
    out.reserve(std::strlen(unit) * count);
    for (std::size_t i = 0; i < count; ++i) {
        out += unit;
    }
    return out;
}

inline std::string paint(bool enabled, const char* code, std::string_view text) {
    if (!enabled) {
        return std::string(text);
    }
    return std::string(code) + std::string(text) + kReset;
}

inline std::string trimRight(std::string text) {
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.pop_back();
    }
    return text;
}

inline std::string trimNewlines(const std::string& text) {
    const std::size_t first = text.find_first_not_of("\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = text.find_last_not_of("\r\n");
    return text.substr(first, last - first + 1);
}

inline std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::string current;
    for (char character : text) {
        if (character == '\n') {
            if (!current.empty() && current.back() == '\r') {
                current.pop_back();
            }
            lines.push_back(current);
            current.clear();
        } else {
            current.push_back(character);
        }
    }
    if (!current.empty()) {
        if (current.back() == '\r') {
            current.pop_back();
        }
        lines.push_back(current);
    }
    return lines;
}

inline std::vector<std::string> wrap(const std::string& text, std::size_t maxWidth) {
    if (maxWidth == 0) {
        maxWidth = 1;
    }

    std::vector<std::string> lines;
    std::string line;
    std::size_t lineWidth = 0;
    std::size_t index = 0;

    while (index < text.size()) {
        while (index < text.size() && text[index] == ' ') {
            ++index;
        }
        if (index >= text.size()) {
            break;
        }

        const std::size_t start = index;
        while (index < text.size() && text[index] != ' ') {
            ++index;
        }
        const std::string word = text.substr(start, index - start);
        const std::size_t wordWidth = displayWidth(word);

        if (line.empty()) {
            line = word;
            lineWidth = wordWidth;
        } else if (lineWidth + 1 + wordWidth <= maxWidth) {
            line += ' ';
            line += word;
            lineWidth += 1 + wordWidth;
        } else {
            lines.push_back(line);
            line = word;
            lineWidth = wordWidth;
        }
    }

    if (!line.empty()) {
        lines.push_back(line);
    }
    if (lines.empty()) {
        lines.push_back("");
    }
    return lines;
}

inline bool isPreformatted(const std::string& line) {
    return !line.empty() && (line.front() == ' ' || line.front() == '\t');
}

inline void appendWrapped(std::string& out,
                          const std::string& text,
                          std::size_t indent,
                          std::size_t maxWidth,
                          const std::string& firstIndent = {}) {
    const auto lines = wrap(text, maxWidth);
    bool first = true;
    for (const auto& line : lines) {
        out += first ? firstIndent : repeat(" ", indent);
        out += line;
        out += '\n';
        first = false;
    }
}

inline void appendBody(std::string& out,
                       const std::string& body,
                       std::size_t indent,
                       std::size_t maxWidth) {
    const auto lines = splitLines(trimNewlines(body));
    bool previousBlank = false;

    for (const auto& line : lines) {
        if (line.empty()) {
            if (!previousBlank) {
                out += '\n';
            }
            previousBlank = true;
            continue;
        }
        previousBlank = false;

        if (isPreformatted(line)) {
            out += repeat(" ", indent);
            out += line;
            out += '\n';
            continue;
        }

        appendWrapped(out, line, indent, maxWidth, repeat(" ", indent));
    }
}

} // namespace detail

inline std::string render(const jmx::response::Response& response,
                          const RenderOptions& options) {
    using namespace detail;

    const bool color = options.color;
    const unsigned totalWidth =
        std::min<unsigned>(std::max<unsigned>(options.width, 24U), 100U);
    const std::size_t indent = 2;
    const std::size_t usable = totalWidth - indent;

    const char* accent = toneColor(response.tone);
    const std::string dot = paint(color, accent, "●");

    const std::string headingRaw =
        response.heading.empty() ? (response.ok ? "SUCCESS" : "ERROR")
                                 : response.heading;
    constexpr std::size_t kHeadingColumn = 16;
    std::string headingPadded = headingRaw;
    const std::size_t headingWidth = displayWidth(headingRaw);
    if (headingWidth < kHeadingColumn) {
        headingPadded.append(kHeadingColumn - headingWidth, ' ');
    }
    const std::string heading = paint(color, accent, headingPadded);
    const std::size_t prefixWidth =
        indent + 1 + 1 + std::max(headingWidth, kHeadingColumn) + 2;
    const std::string prefix =
        repeat(" ", indent) + dot + " " + heading + "  ";

    std::string out;

    if (response.title.empty()) {
        out += trimRight(repeat(" ", indent) + dot + " " +
                         paint(color, accent, headingRaw));
        out += '\n';
    } else {
        const std::size_t titleWidth =
            totalWidth > prefixWidth ? totalWidth - prefixWidth : 16;
        const auto titleLines = wrap(response.title, titleWidth);
        out += prefix + titleLines.front() + '\n';
        for (std::size_t i = 1; i < titleLines.size(); ++i) {
            out += repeat(" ", prefixWidth) + titleLines[i] + '\n';
        }
    }

    const std::size_t ruleWidth = std::min<std::size_t>(usable, 72);
    out += repeat(" ", indent) +
           paint(color, kDim, repeat("─", ruleWidth)) + '\n';

    if (!response.fields.empty()) {
        std::size_t labelWidth = 0;
        for (const auto& field : response.fields) {
            labelWidth = std::max(labelWidth, displayWidth(field.label));
        }
        labelWidth = std::min<std::size_t>(labelWidth, 20);

        for (const auto& field : response.fields) {
            std::string label = field.label;
            const std::size_t actualWidth = displayWidth(label);
            if (actualWidth < labelWidth) {
                label.append(labelWidth - actualWidth, ' ');
            }

            const std::size_t valueWidth =
                usable > labelWidth + 2 ? usable - labelWidth - 2 : 16;
            const auto valueLines = splitLines(trimNewlines(field.value));
            if (valueLines.empty()) {
                out += repeat(" ", indent) + paint(color, kDim, label) + '\n';
                continue;
            }

            bool first = true;
            for (const auto& valueLine : valueLines) {
                const auto pieces = wrap(valueLine, valueWidth);
                for (const auto& piece : pieces) {
                    if (first) {
                        out += repeat(" ", indent) +
                               paint(color, kDim, label) + "  " + piece + '\n';
                        first = false;
                    } else {
                        out += repeat(" ", indent + labelWidth + 2) +
                               piece + '\n';
                    }
                }
            }
        }
    }

    if (!response.body.empty()) {
        if (!response.fields.empty()) {
            out += '\n';
        }
        appendBody(out, response.body, indent, usable);
    }

    if (!response.items.empty()) {
        if (!response.fields.empty() || !response.body.empty()) {
            out += '\n';
        }
        for (const auto& item : response.items) {
            const std::size_t itemWidth = usable > 2 ? usable - 2 : 16;
            const auto pieces = wrap(item, itemWidth);
            bool first = true;
            for (const auto& piece : pieces) {
                if (first) {
                    out += repeat(" ", indent) +
                           paint(color, kDim, "•") + " " + piece + '\n';
                    first = false;
                } else {
                    out += repeat(" ", indent + 2) + piece + '\n';
                }
            }
        }
    }

    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out + '\n';
}

inline std::string render(const jmx::response::Response& response) {
    return render(response, detectOptions());
}

} // namespace jmx::ui
