// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// The protocol between vela-polkit-agent and vela-polkit-prompt
// (docs/polkit-agent.md §5): one message per line, a word, a space, an
// argument. In the argument, "\" and newline become "\\" and "\n". Standard
// library only: both the agent (GLib) and the prompt (Qt) use it.

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>

#include <string.h> // explicit_bzero

namespace vela::polkit {

// The password passes through some of these strings (§9). Where it may, no
// heap block is freed with bytes still in it: buffers are sized once and
// wiped with explicit_bzero(), which the compiler can't drop as a dead store.

inline void wipe(void* data, size_t size)
{
    if (data && size > 0) {
        ::explicit_bzero(data, size);
    }
}

// Overwrites a string before freeing it (for passwords; see §9).
inline void wipe(std::string& text)
{
    wipe(text.data(), text.size());
    text.clear();
}

inline size_t escapedSize(std::string_view text)
{
    size_t size = text.size();
    for (char c : text) {
        size += c == '\\' || c == '\n' || c == '\r';
    }
    return size;
}

// Never grows past what escapedSize() reserved: no reallocation.
inline void appendEscaped(std::string& out, std::string_view text)
{
    for (char c : text) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else {
            out += c;
        }
    }
}

inline std::string escape(std::string_view text)
{
    std::string out;
    out.reserve(escapedSize(text));
    appendEscaped(out, text);
    return out;
}

// Into out, which is wiped first: the unescaped text is never longer.
inline void unescapeInto(std::string& out, std::string_view text)
{
    wipe(out);
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\\' || i + 1 == text.size()) {
            out += text[i];
            continue;
        }
        const char next = text[++i];
        out += next == 'n' ? '\n' : next == 'r' ? '\r' : next;
    }
}

inline std::string unescape(std::string_view text)
{
    std::string out;
    unescapeInto(out, text);
    return out;
}

// "word argument\n", with the argument escaped, in one exact allocation. Not
// "format": with std::string arguments, argument-dependent lookup would find
// std::format.
inline std::string encode(std::string_view word, std::string_view argument = {})
{
    std::string line;
    line.reserve(word.size() + (argument.empty() ? 0 : 1 + escapedSize(argument)) + 1);
    line.append(word);
    if (!argument.empty()) {
        line += ' ';
        appendEscaped(line, argument);
    }
    line += '\n';
    return line;
}

struct Message {
    std::string word;
    std::string argument; // already unescaped
};

// A line without its final newline, into message, without temporaries: the
// agent wipes message.argument after a "response". Empty lines: no message.
inline bool parse(std::string_view line, Message& message)
{
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    if (line.empty()) {
        return false;
    }
    const size_t space = line.find(' ');
    message.word.assign(line.substr(0, space));
    if (space == std::string_view::npos) {
        wipe(message.argument);
    } else {
        unescapeInto(message.argument, line.substr(space + 1));
    }
    return true;
}

inline std::optional<Message> parse(std::string_view line)
{
    Message message;
    if (!parse(line, message)) {
        return std::nullopt;
    }
    return message;
}

// Collects what comes from a pipe and returns the complete lines. The
// prompt's answers pass through it in the agent: it never frees or leaves
// behind a block with bytes in it.
class LineBuffer {
public:
    LineBuffer() = default;
    LineBuffer(const LineBuffer&) = delete;
    LineBuffer& operator=(const LineBuffer&) = delete;
    ~LineBuffer() { wipe(); }

    void append(std::string_view data)
    {
        if (data.size() > m_pending.capacity() - m_pending.size()) {
            // Growing in place would free the old block as it is.
            std::string grown;
            grown.reserve(std::max(m_pending.size() + data.size(), 2 * m_pending.capacity()));
            grown.append(m_pending);
            polkit::wipe(m_pending);
            m_pending.swap(grown);
        }
        m_pending.append(data);
    }

    // line is wiped first: whatever it held doesn't survive a reallocation.
    bool next(std::string& line)
    {
        const size_t end = m_pending.find('\n');
        if (end == std::string::npos) {
            return false;
        }
        polkit::wipe(line);
        line.assign(m_pending.data(), end);
        // Not erase(): it would leave the line's bytes past the new end.
        const size_t consumed = end + 1;
        const size_t rest = m_pending.size() - consumed;
        std::memmove(m_pending.data(), m_pending.data() + consumed, rest);
        polkit::wipe(m_pending.data() + rest, consumed);
        m_pending.resize(rest);
        return true;
    }

    // No newline for too long: the writer doesn't follow the protocol.
    size_t pendingSize() const { return m_pending.size(); }

    // The password may have passed through here: wipe it from memory.
    void wipe() { polkit::wipe(m_pending); }

private:
    std::string m_pending;
};

} // namespace vela::polkit
