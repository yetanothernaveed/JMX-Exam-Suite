#pragma once

// response.hpp - semantic response envelopes for the jmxd <-> jmx channel.
//
// The daemon describes *what happened* (status, tone, heading, fields, body)
// and the CLI decides *how it looks*. This keeps terminal styling out of the
// privileged daemon and makes every command consistent.
//
// Responses are JSON objects prefixed by "jmx_response": 1. Plain-text
// responses are still accepted so a newer CLI can talk to an older daemon.

#include "../lib/json.hpp"

#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace jmx::response {

// Positive -> green, Negative -> red, Notice -> amber.
enum class Tone {
    Positive,
    Negative,
    Notice,
};

struct Field {
    std::string label;
    std::string value;
};

struct Response {
    bool ok = true;
    Tone tone = Tone::Positive;
    std::string heading = "SUCCESS";
    std::string title;
    std::vector<Field> fields;
    std::string body;
    std::vector<std::string> items;

    std::string encode() const;
};

inline const char* tone_name(Tone tone) {
    switch (tone) {
        case Tone::Positive: return "positive";
        case Tone::Negative: return "negative";
        case Tone::Notice: return "notice";
    }
    return "positive";
}

inline Tone tone_from_name(std::string_view name) {
    if (name == "negative") return Tone::Negative;
    if (name == "notice") return Tone::Notice;
    return Tone::Positive;
}

namespace detail {

inline std::string trim(const std::string& text) {
    std::size_t first = 0;
    while (first < text.size() &&
           std::isspace(static_cast<unsigned char>(text[first]))) {
        ++first;
    }
    std::size_t last = text.size();
    while (last > first &&
           std::isspace(static_cast<unsigned char>(text[last - 1]))) {
        --last;
    }
    return text.substr(first, last - first);
}

inline bool has_error_prefix(const std::string& text) {
    static constexpr std::string_view prefix = "error:";
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) != prefix[i]) {
            return false;
        }
    }
    return true;
}

inline void assign_headline(Response& response, const std::string& text) {
    const std::string cleaned = trim(text);
    if (cleaned.empty()) {
        return;
    }
    const std::size_t newline = cleaned.find('\n');
    if (newline == std::string::npos) {
        response.title = cleaned;
        return;
    }
    response.title = trim(cleaned.substr(0, newline));
    response.body = trim(cleaned.substr(newline + 1));
}

inline std::string string_value(const nlohmann::json& object,
                                const char* key,
                                const std::string& fallback = {}) {
    const auto it = object.find(key);
    if (it != object.end() && it->is_string()) {
        return it->get<std::string>();
    }
    return fallback;
}

} // namespace detail

inline std::string Response::encode() const {
    nlohmann::json json;
    json["jmx_response"] = 1;
    json["status"] = ok ? "success" : "error";
    json["tone"] = tone_name(tone);
    json["heading"] = heading;
    json["title"] = title;
    json["body"] = body;

    json["fields"] = nlohmann::json::array();
    for (const auto& field : fields) {
        json["fields"].push_back({{"label", field.label}, {"value", field.value}});
    }

    json["items"] = nlohmann::json::array();
    for (const auto& item : items) {
        json["items"].push_back(item);
    }

    return json.dump();
}

inline Response success(const std::string& title, const std::string& body = {}) {
    Response response;
    response.ok = true;
    response.tone = Tone::Positive;
    response.heading = "SUCCESS";
    response.title = title;
    response.body = body;
    return response;
}

inline Response error(const std::string& title, const std::string& body = {}) {
    Response response;
    response.ok = false;
    response.tone = Tone::Negative;
    response.heading = "ERROR";
    response.title = title;
    response.body = body;
    return response;
}

inline Response notice(const std::string& title, const std::string& body = {}) {
    Response response;
    response.ok = true;
    response.tone = Tone::Notice;
    response.heading = "NOTICE";
    response.title = title;
    response.body = body;
    return response;
}

// Build an error response from free-form server/daemon text. An existing
// "ERROR:" prefix is removed so it does not appear twice in the rendered panel.
inline Response error_from_text(const std::string& text) {
    Response response;
    response.ok = false;
    response.tone = Tone::Negative;
    response.heading = "ERROR";

    std::string cleaned = text;
    std::size_t first = 0;
    while (first < cleaned.size() &&
           std::isspace(static_cast<unsigned char>(cleaned[first]))) {
        ++first;
    }
    cleaned = cleaned.substr(first);
    if (detail::has_error_prefix(cleaned)) {
        cleaned = cleaned.substr(6);
    }

    detail::assign_headline(response, cleaned);
    if (response.title.empty()) {
        response.title = "Something went wrong";
    }
    return response;
}

// Convert a legacy plain-text response into a Response. Older daemons use
// "ERROR: ..." for failures and raw text for success; both are handled.
inline Response from_plain_text(const std::string& raw) {
    std::string text = raw;

    std::size_t first = 0;
    while (first < text.size() &&
           std::isspace(static_cast<unsigned char>(text[first]))) {
        ++first;
    }

    // Drop the old emoji success banner ("\n\n🟢🟢🟢 SUCCESS 🟢🟢🟢").
    if (text.compare(first, std::string("🟢").size(), "🟢") == 0) {
        const std::size_t newline = text.find('\n', first);
        if (newline == std::string::npos) {
            text.clear();
        } else {
            text = text.substr(newline + 1);
        }
        first = 0;
        while (first < text.size() &&
               std::isspace(static_cast<unsigned char>(text[first]))) {
            ++first;
        }
    }

    if (detail::has_error_prefix(text.substr(first))) {
        return error_from_text(text.substr(first));
    }

    Response response;
    response.ok = true;
    response.tone = Tone::Positive;
    response.heading = "SUCCESS";
    detail::assign_headline(response, text);
    if (response.title.empty()) {
        response.title = "Done";
    }
    return response;
}

inline Response decode(const std::string& raw) {
    const nlohmann::json parsed = nlohmann::json::parse(raw, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object() ||
        !parsed.contains("jmx_response") ||
        !parsed["jmx_response"].is_number_integer() ||
        parsed["jmx_response"].get<int>() != 1) {
        return from_plain_text(raw);
    }

    Response response;
    if (parsed.contains("status") && parsed["status"].is_string()) {
        response.ok = parsed["status"].get<std::string>() != "error";
    }
    if (parsed.contains("tone") && parsed["tone"].is_string()) {
        response.tone = tone_from_name(parsed["tone"].get<std::string>());
    } else {
        response.tone = response.ok ? Tone::Positive : Tone::Negative;
    }

    response.heading = detail::string_value(
        parsed, "heading", response.ok ? "SUCCESS" : "ERROR");
    response.title = detail::string_value(parsed, "title");
    response.body = detail::string_value(parsed, "body");

    const auto fields = parsed.find("fields");
    if (fields != parsed.end() && fields->is_array()) {
        for (const auto& field : *fields) {
            if (field.is_object()) {
                response.fields.push_back({
                    detail::string_value(field, "label"),
                    detail::string_value(field, "value")
                });
            } else if (field.is_array() && field.size() == 2 &&
                       field[0].is_string() && field[1].is_string()) {
                response.fields.push_back({
                    field[0].get<std::string>(),
                    field[1].get<std::string>()
                });
            }
        }
    }

    const auto items = parsed.find("items");
    if (items != parsed.end() && items->is_array()) {
        for (const auto& item : *items) {
            if (item.is_string()) {
                response.items.push_back(item.get<std::string>());
            }
        }
    }

    return response;
}

} // namespace jmx::response
