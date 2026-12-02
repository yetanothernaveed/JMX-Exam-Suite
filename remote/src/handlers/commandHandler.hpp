#pragma once

#include "../utils/base64.hpp"
#include "../utils/connectToServer.hpp"
#include "../utils/response.hpp"
#include "../lib/json.hpp"
#include "../session/sessionManager.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <climits>
#include <unordered_set>
#include <vector>

namespace command_handler {
    // File types that may be placed in the exam workspace as question assets.
    inline bool is_supported_question_extension(const std::string& extension) {
        static constexpr std::array<std::string_view, 14> supported = {
            ".md", ".txt", ".java", ".py", ".cpp", ".c", ".h",
            ".pdf", ".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp"
        };
        for (std::string_view candidate : supported) {
            if (extension == candidate) {
                return true;
            }
        }
        return false;
    }

    // Writes every question returned by the server into <workspace>/<qid>/.
    // A filename prefixed with "writable_" is written without the prefix and
    // with kiosk write permission; every other file stays read-only.
    // Text questions keep their original content; assets marked with
    // "encoding": "base64" are decoded and written as binary files.
    inline bool writeQuestionFiles(const nlohmann::json& questions,
                                   const fs::path& workspace,
                                   std::string& error,
                                   uid_t privileged_uid = 0,
                                   gid_t privileged_gid = 0) {
        exam_workspace_handler::UniqueFd workspace_fd;
        uid_t kiosk_uid{};
        gid_t kiosk_gid{};
        if (!exam_workspace_handler::open_workspace_directory(
                workspace, workspace_fd, kiosk_uid, kiosk_gid, error)) {
            return false;
        }

        std::unordered_set<std::string> destinations;

        for (const auto& question : questions) {
            const std::string qid = question.value("qid", std::string{});
            if (!exam_workspace_handler::is_safe_path_component(qid)) {
                error = "Server returned an invalid question ID";
                return false;
            }

            std::string extension = question.value("extension", std::string{});
            if (!extension.empty() && extension.front() != '.') {
                extension.insert(extension.begin(), '.');
            }
            if (!is_supported_question_extension(extension)) {
                error = "Server returned an unsupported file extension for question '" + qid + "'";
                return false;
            }

            std::string raw_filename = question.value("filename", std::string{});
            if (raw_filename.empty()) {
                raw_filename = qid + extension;
            }

            std::string filename;
            bool writable = false;
            if (!exam_workspace_handler::resolve_question_filename(
                    raw_filename, filename, writable, error)) {
                error = "Server returned an invalid filename for question '" + qid +
                        "': " + error;
                return false;
            }

            std::string final_extension = fs::path(filename).extension().string();
            std::transform(final_extension.begin(), final_extension.end(),
                           final_extension.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (final_extension != extension) {
                error = "Server returned a filename whose extension does not match the payload for question '" +
                        qid + "'";
                return false;
            }

            const std::string destination = qid + "/" + filename;
            if (!destinations.insert(destination).second) {
                error = "Server returned duplicate question file '" + destination + "'";
                return false;
            }

            const std::string encoding = question.value("encoding", std::string{"text"});
            // get_ref avoids a second copy of a potentially large base64 string.
            const std::string& content = question.at("content").get_ref<const std::string&>();

            std::vector<std::uint8_t> bytes;
            if (encoding == "base64") {
                std::string decode_error;
                if (!jmx::base64::decode(content, bytes, decode_error, jmx::kMaxMessageSize)) {
                    error = "Failed to decode question asset '" + filename + "': " + decode_error;
                    return false;
                }
            } else if (encoding != "text" && encoding != "utf-8") {
                error = "Unsupported encoding '" + encoding + "' for question '" + qid + "'";
                return false;
            }

            exam_workspace_handler::UniqueFd directory_fd;
            if (!exam_workspace_handler::ensure_question_directory(
                    workspace_fd.get(), qid, privileged_uid, privileged_gid,
                    directory_fd, error)) {
                return false;
            }

            const char* data = encoding == "base64"
                ? reinterpret_cast<const char*>(bytes.data())
                : content.data();
            const std::size_t size = encoding == "base64" ? bytes.size() : content.size();

            if (!exam_workspace_handler::write_question_file(
                    directory_fd.get(), filename, data, size, writable,
                    kiosk_uid, kiosk_gid, privileged_uid, privileged_gid, error)) {
                return false;
            }
        }

        return true;
    }


    inline std::string handleHello(const nlohmann::json& request) {
        const nlohmann::json& payload = request.value("payload", nlohmann::json::object());

        if (!payload.value("server", false)) {
            auto response = jmx::response::success("Hello", "JMX daemon is online.");
            response.heading = "ONLINE";
            return response.encode();
        }

        exam_workspace_handler::UniqueFd serverFd;
        serverFd.reset(server::connectToServer());
        if (serverFd.get() < 0) {
            return jmx::response::error(
                "Could not connect to the exam server",
                "The server may be down or unreachable.\n"
                "Contact the exam administrator.").encode();
        }

        std::string raw_response {};
        try {
            if (!jmx::sendMessage(serverFd.get(), request.dump())) {
                return jmx::response::error(
                    "Could not send the greeting to the exam server",
                    "The connection was closed before the request was sent.").encode();
            }
            if (!jmx::recvMessage(serverFd.get(), raw_response)) {
                return jmx::response::error(
                    "No response from the exam server",
                    "The server closed the connection or sent an invalid reply.").encode();
            }
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not reach the exam server", e.what()).encode();
        }

        const nlohmann::json responseJson =
            nlohmann::json::parse(raw_response, nullptr, false);
        if (responseJson.is_discarded()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server reply was not valid JSON.").encode();
        }
        if (responseJson.value("status", std::string{}) == "ERROR") {
            return jmx::response::error_from_text(
                responseJson.value("message", std::string{"The server rejected the request."})).encode();
        }

        auto response = jmx::response::success(
            "Server greeting",
            responseJson.value("message", std::string{"The exam server is reachable."}));
        response.heading = "ONLINE";
        return response.encode();
    }

    inline std::string handleStart(const nlohmann::json& payload) {
        SessionManager sessionManager;
        if (sessionManager.check_session_exists()) {
            return jmx::response::error(
                "A session is already active",
                "End the current session before starting a new one.\n"
                "Use `jmx end` to close the current session.").encode();
        }

        exam_workspace_handler::UniqueFd serverFd;
        serverFd.reset(server::connectToServer());
        if (serverFd.get() < 0) {
            return jmx::response::error(
                "Could not connect to the exam server",
                "The server may be down or unreachable.\n"
                "Contact the exam administrator.").encode();
        }

        std::string raw_response {};
        try {
            if (!jmx::sendMessage(serverFd.get(), payload.dump())) {
                return jmx::response::error(
                    "Could not send the start request",
                    "The connection was closed before the request was sent.").encode();
            }
            if (!jmx::recvMessage(serverFd.get(), raw_response)) {
                return jmx::response::error(
                    "No response from the exam server",
                    "The server closed the connection or sent an invalid reply.").encode();
            }
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not reach the exam server", e.what()).encode();
        }

        const nlohmann::json responseJson =
            nlohmann::json::parse(raw_response, nullptr, false);
        if (responseJson.is_discarded()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server reply was not valid JSON.").encode();
        }
        if (responseJson.value("status", std::string{}) == "ERROR") {
            return jmx::response::error_from_text(
                responseJson.value("message", std::string{"The server rejected the request."})).encode();
        }

        const nlohmann::json responsePayload =
            responseJson.value("payload", nlohmann::json::object());
        const std::string student_id = responsePayload.value("student_id", std::string{});
        const std::string student_name = responsePayload.value("student_name", std::string{});
        const std::string exam_id = responsePayload.value("exam_id", std::string{});
        if (student_id.empty()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server did not return a student ID.").encode();
        }

        std::string error;
        if (!sessionManager.create_session(error, student_id, student_name, exam_id)) {
            return jmx::response::error_from_text(error).encode();
        }

        try {
            exam_workspace_handler::clear_directory();
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not prepare the exam workspace", e.what()).encode();
        }

        const nlohmann::json questions =
            responsePayload.value("questions", nlohmann::json::array());
        if (!questions.is_array()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server did not return a question list.").encode();
        }

        try {
            std::string write_error;
            if (!writeQuestionFiles(
                    questions,
                    fs::path(DaemonSettings().workspace_directory), write_error)) {
                return jmx::response::error_from_text(write_error).encode();
            }
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not write questions to the exam workspace", e.what()).encode();
        }

        auto response = jmx::response::success("Exam session started");
        response.fields = {
            {"Student ID", student_id},
            {"Student Name", student_name},
            {"Exam ID", exam_id}
        };
        response.body = "Good luck — do your best!";
        return response.encode();
    }

    inline std::string handleEnd() {
        SessionManager sessionManager;
        if (!sessionManager.check_session_exists()) {
            return jmx::response::error(
                "No active session",
                "There is no session to end.").encode();
        }

        exam_workspace_handler::UniqueFd serverFd;
        serverFd.reset(server::connectToServer());
        const bool connected = serverFd.get() >= 0;

        if (connected) {
            nlohmann::json message = {
                {"action", "end"},
                {"payload", {
                    {"student_id", sessionManager.get_student_id()},
                    {"exam_id", sessionManager.get_exam_id()}
                }}
            };

            std::string raw_response {};
            try {
                if (!jmx::sendMessage(serverFd.get(), message.dump())) {
                    return jmx::response::error(
                        "Could not send the end request",
                        "The connection was closed before the request was sent.").encode();
                }
                if (!jmx::recvMessage(serverFd.get(), raw_response)) {
                    return jmx::response::error(
                        "No response from the exam server",
                        "The server closed the connection or sent an invalid reply.").encode();
                }
            } catch (const std::exception& e) {
                return jmx::response::error(
                    "Could not reach the exam server", e.what()).encode();
            }

            const nlohmann::json responseJson =
                nlohmann::json::parse(raw_response, nullptr, false);
            if (responseJson.is_discarded()) {
                return jmx::response::error(
                    "Malformed response from the exam server",
                    "The server reply was not valid JSON.").encode();
            }
            if (responseJson.value("status", std::string{}) == "ERROR") {
                return jmx::response::error_from_text(
                    responseJson.value("message", std::string{"The server rejected the request."})).encode();
            }
        }

        std::string error;
        if (!sessionManager.delete_session(error)) {
            return jmx::response::error_from_text(error).encode();
        }

        if (!connected) {
            return jmx::response::notice(
                "Session ended locally",
                "The exam server could not be reached, but your local session was closed.\n"
                "Submitted answers remain stored on the server.").encode();
        }

        return jmx::response::success(
            "Exam session ended",
            "Thank you for using JMX.").encode();
    }

    inline std::string handleGetQuestions() {
        SessionManager sessionManager;
        if (!sessionManager.check_session_exists()) {
            return jmx::response::error(
                "No active session",
                "Start a session with `jmx start --id <student-id>` before fetching questions.").encode();
        }

        exam_workspace_handler::UniqueFd serverFd;
        serverFd.reset(server::connectToServer());
        if (serverFd.get() < 0) {
            return jmx::response::error(
                "Could not connect to the exam server",
                "The server may be down or unreachable.\n"
                "Contact the exam administrator.").encode();
        }

        nlohmann::json message = {
            {"action", "get_questions"}
        };

        std::string raw_response {};
        try {
            if (!jmx::sendMessage(serverFd.get(), message.dump())) {
                return jmx::response::error(
                    "Could not send the request to the exam server",
                    "The connection was closed before the request was sent.").encode();
            }
            if (!jmx::recvMessage(serverFd.get(), raw_response)) {
                return jmx::response::error(
                    "No response from the exam server",
                    "The server closed the connection or sent an invalid reply.").encode();
            }
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not fetch questions", e.what()).encode();
        }

        const nlohmann::json responseJson =
            nlohmann::json::parse(raw_response, nullptr, false);
        if (responseJson.is_discarded()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server reply was not valid JSON.").encode();
        }
        if (responseJson.value("status", std::string{}) == "ERROR") {
            return jmx::response::error_from_text(
                responseJson.value("message", std::string{"The server rejected the request."})).encode();
        }

        const nlohmann::json responsePayload =
            responseJson.value("payload", nlohmann::json::object());
        const nlohmann::json questions =
            responsePayload.value("questions", nlohmann::json::array());
        if (!questions.is_array()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server did not return a question list.").encode();
        }

        try {
            std::string write_error;
            if (!writeQuestionFiles(
                    questions,
                    fs::path(DaemonSettings().workspace_directory), write_error)) {
                return jmx::response::error_from_text(write_error).encode();
            }
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not write questions to the exam workspace", e.what()).encode();
        }

        auto response = jmx::response::success("Questions updated");
        const std::size_t count = questions.size();
        response.fields = {
            {"Saved", std::to_string(count) + (count == 1 ? " file" : " files")},
            {"Workspace", DaemonSettings().workspace_directory}
        };
        response.body = "Your question files are ready in the exam workspace.";
        return response.encode();
    }

    inline std::string handleGetSubmissions(const nlohmann::json& request, bool best_only) {
        DaemonSettings settings;
        SessionManager sessionManager;
        if (!sessionManager.check_session_exists()) {
            return jmx::response::error(
                "No active session",
                "Start a session before fetching submissions.").encode();
        }

        std::string qid;
        try {
            qid = request.at("payload").at("qid").get<std::string>();
        } catch (const std::exception&) {
            return jmx::response::error(
                "Missing question ID",
                "Pass the question ID with `--question-id`.").encode();
        }
        if (qid.empty()) {
            return jmx::response::error(
                "Missing question ID",
                "Pass the question ID with `--question-id`.").encode();
        }

        exam_workspace_handler::UniqueFd serverFd;
        serverFd.reset(server::connectToServer());
        if (serverFd.get() < 0) {
            return jmx::response::error(
                "Could not connect to the exam server",
                "The server may be down or unreachable.\n"
                "Contact the exam administrator.").encode();
        }

        nlohmann::json message = {
            {"action", best_only ? "get_best_submission" : "get_recent_submissions"},
            {"payload", {
                {"qid", qid},
                {"student_id", sessionManager.get_student_id()}
            }}
        };

        std::string raw_response {};
        try {
            if (!jmx::sendMessage(serverFd.get(), message.dump())) {
                return jmx::response::error(
                    "Could not send the request to the exam server",
                    "The connection was closed before the request was sent.").encode();
            }
            if (!jmx::recvMessage(serverFd.get(), raw_response)) {
                return jmx::response::error(
                    "No response from the exam server",
                    "The server closed the connection or sent an invalid reply.").encode();
            }
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not fetch submissions", e.what()).encode();
        }

        const nlohmann::json responseJson =
            nlohmann::json::parse(raw_response, nullptr, false);
        if (responseJson.is_discarded()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server reply was not valid JSON.").encode();
        }
        if (responseJson.value("status", std::string{}) == "ERROR") {
            return jmx::response::error_from_text(
                responseJson.value("message", std::string{"The server rejected the request."})).encode();
        }

        std::string response_message = best_only
            ? "Best submission fetched successfully."
            : "Recent submissions fetched successfully.";
        if (responseJson.contains("message") && responseJson["message"].is_string()) {
            response_message = responseJson["message"].get<std::string>();
        }

        const nlohmann::json responsePayload =
            responseJson.value("payload", nlohmann::json::object());
        const nlohmann::json submissions =
            responsePayload.value("submissions", nlohmann::json::array());
        if (!submissions.is_array()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server did not return a submission list.").encode();
        }

        const std::string folder_name = best_only ? "best-submissions" : "recent-submissions";
        const std::filesystem::path folder_path =
            std::filesystem::path(settings.workspace_directory) / folder_name;

        std::string folder_error;
        if (!exam_workspace_handler::reset_directory(folder_path, folder_error)) {
            return jmx::response::error(
                "Could not prepare the submissions folder", folder_error).encode();
        }

        if (submissions.empty()) {
            return jmx::response::notice(
                "No submissions found", response_message).encode();
        }

        std::vector<std::string> saved_files;
        try {
            for (const auto& submission : submissions) {
                if (!submission.is_object() ||
                    !submission.contains("filename") || !submission["filename"].is_string() ||
                    !submission.contains("content") || !submission["content"].is_string()) {
                    return jmx::response::error(
                        "Malformed submission from the exam server",
                        "A submission was missing its filename or content.").encode();
                }

                const std::string filename = submission["filename"].get<std::string>();
                const std::filesystem::path filename_path(filename);

                // The server supplies the filename. Keep it a plain file name
                // so a malformed response cannot write outside the folder.
                if (filename.empty() || filename_path.filename() != filename_path) {
                    return jmx::response::error(
                        "Invalid submission filename",
                        "The server returned a filename with a path component.").encode();
                }

                if (!exam_workspace_handler::write_file_to_directory(
                        folder_path,
                        filename,
                        submission["content"].get<std::string>())) {
                    return jmx::response::error(
                        "Could not save a submission",
                        "The daemon could not write to " + folder_path.string() + ".").encode();
                }

                saved_files.push_back(filename);
            }
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not save the submissions", e.what()).encode();
        }

        auto response = jmx::response::success(
            best_only ? "Best submission saved" : "Recent submissions saved",
            response_message);
        response.fields = {{"Folder", folder_path.string()}};
        response.items = std::move(saved_files);
        return response.encode();
    }

    inline std::string handleGetRecentSubmissions(const nlohmann::json& request) {
        return handleGetSubmissions(request, false);
    }

    inline std::string handleGetBestSubmission(const nlohmann::json& request) {
        return handleGetSubmissions(request, true);
    }

    inline std::string padRight(const std::string& text, std::size_t width) {
        if (text.size() >= width) {
            return text;
        }
        return text + std::string(width - text.size(), ' ');
    }

    inline std::string padLeft(const std::string& text, std::size_t width) {
        if (text.size() >= width) {
            return text;
        }
        return std::string(width - text.size(), ' ') + text;
    }

    inline std::string joinLines(const std::vector<std::string>& lines) {
        std::string out;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (i != 0) {
                out += '\n';
            }
            out += lines[i];
        }
        return out;
    }

    inline std::string handleGetStats() {
        SessionManager sessionManager;
        if (!sessionManager.check_session_exists()) {
            return jmx::response::error(
                "No active session",
                "Start a session before viewing statistics.").encode();
        }

        exam_workspace_handler::UniqueFd serverFd;
        serverFd.reset(server::connectToServer());
        if (serverFd.get() < 0) {
            return jmx::response::error(
                "Could not connect to the exam server",
                "The server may be down or unreachable.\n"
                "Contact the exam administrator.").encode();
        }

        nlohmann::json message = {
            {"action", "get_stats"},
            {"payload", {
                {"student_id", sessionManager.get_student_id()}
            }}
        };

        std::string raw_response {};
        try {
            if (!jmx::sendMessage(serverFd.get(), message.dump())) {
                return jmx::response::error(
                    "Could not send the request to the exam server",
                    "The connection was closed before the request was sent.").encode();
            }
            if (!jmx::recvMessage(serverFd.get(), raw_response)) {
                return jmx::response::error(
                    "No response from the exam server",
                    "The server closed the connection or sent an invalid reply.").encode();
            }
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not fetch statistics", e.what()).encode();
        }

        const nlohmann::json responseJson =
            nlohmann::json::parse(raw_response, nullptr, false);
        if (responseJson.is_discarded()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server reply was not valid JSON.").encode();
        }
        if (responseJson.value("status", std::string{}) == "ERROR") {
            return jmx::response::error_from_text(
                responseJson.value("message", std::string{"The server rejected the request."})).encode();
        }

        const nlohmann::json responsePayload =
            responseJson.value("payload", nlohmann::json::object());
        const std::string message_text =
            responseJson.value("message", std::string{"Statistics retrieved."});

        auto response = jmx::response::success("Performance summary", message_text);
        response.fields = {{"Student", sessionManager.get_student_id()}};

        const nlohmann::json rows = responsePayload.value("rows", nlohmann::json());
        if (rows.is_array() && !rows.empty()) {
            std::size_t question_width = std::string("Question").size();
            for (const auto& row : rows) {
                question_width = std::max(
                    question_width,
                    row.value("question_id", std::string{"?"}).size());
            }
            const std::size_t index_width =
                std::max<std::size_t>(2, std::to_string(rows.size()).size());
            const std::size_t submissions_width = std::string("Submissions").size();
            const std::size_t score_width = std::string("Best score").size();

            std::vector<std::string> lines;
            lines.push_back(
                "  " + padLeft("#", index_width) + "  " +
                padRight("Question", question_width) + "  " +
                padLeft("Submissions", submissions_width) + "  " +
                padLeft("Best score", score_width));
            lines.push_back(
                "  " + std::string(index_width, '-') + "  " +
                std::string(question_width, '-') + "  " +
                std::string(submissions_width, '-') + "  " +
                std::string(score_width, '-'));

            for (std::size_t i = 0; i < rows.size(); ++i) {
                const auto& row = rows[i];
                const std::string question_id =
                    row.value("question_id", std::string{"?"});
                const int submissions = row.value("total_submissions", 0);
                const int best_score = row.value("best_score", 0);
                lines.push_back(
                    "  " + padLeft(std::to_string(i + 1), index_width) + "  " +
                    padRight(question_id, question_width) + "  " +
                    padLeft(std::to_string(submissions), submissions_width) + "  " +
                    padLeft(std::to_string(best_score), score_width));
            }

            response.body = joinLines(lines);
            if (responsePayload.contains("total_score") &&
                responsePayload["total_score"].is_number_integer()) {
                response.fields.push_back({
                    "Total score",
                    std::to_string(responsePayload["total_score"].get<int>())
                });
            }
        } else {
            if (responsePayload.contains("stats") &&
                responsePayload["stats"].is_string()) {
                response.body = responsePayload["stats"].get<std::string>();
            }
            if (response.body.empty()) {
                response.body = "No per-question statistics were returned.";
            }
        }

        return response.encode();
    }

    inline std::string formatScore(const nlohmann::json& result) {
        if (!result.contains("score") || !result["score"].is_number()) {
            return "0";
        }
        const double score = result["score"].get<double>();
        std::ostringstream formatted;
        formatted << std::fixed << std::setprecision(2) << score;
        std::string text = formatted.str();
        while (!text.empty() && text.back() == '0') {
            text.pop_back();
        }
        if (!text.empty() && text.back() == '.') {
            text.pop_back();
        }
        return text.empty() ? "0" : text;
    }

    inline jmx::response::Tone verdictTone(const std::string& verdict) {
        return verdict == "ACCEPTED" ? jmx::response::Tone::Positive
                                     : jmx::response::Tone::Negative;
    }

    inline std::string verdictHeading(const std::string& verdict) {
        if (verdict.empty()) {
            return "UNKNOWN";
        }
        if (verdict == "FORBIDDEN_KEYWORD_ERROR") {
            return "FORBIDDEN KEYWORD";
        }
        if (verdict == "UNKNOWN_ERROR" || verdict == "ERROR") {
            return "SYSTEM ERROR";
        }
        return verdict;
    }

    inline std::string handleSubmit(nlohmann::json request) {
        DaemonSettings settings;
        SessionManager sessionManager;
        if (!sessionManager.check_session_exists()) {
            return jmx::response::error(
                "No active session",
                "Start a session before submitting a solution.").encode();
        }

        std::string qid;
        try {
            qid = request.at("payload").at("qid").get<std::string>();
        } catch (const std::exception&) {
            return jmx::response::error(
                "Missing question ID",
                "Pass the question ID with `--question-id`.").encode();
        }
        if (!exam_workspace_handler::is_safe_path_component(qid)) {
            return jmx::response::error(
                "Invalid question ID",
                "The question ID contains unsupported characters.").encode();
        }

        std::string requested_path;
        try {
            requested_path = request.at("payload").at("filename").get<std::string>();
        } catch (const std::exception&) {
            return jmx::response::error(
                "Missing submission filename",
                "Pass the file path with `--filename`.").encode();
        }

        // Read the file from inside the exam workspace. Relative paths with
        // '/' are allowed, but no path component may be a symlink or '..'.
        exam_workspace_handler::UniqueFd workspace_fd;
        uid_t workspace_uid{};
        gid_t workspace_gid{};
        std::string path_error;
        if (!exam_workspace_handler::open_workspace_directory(
                settings.workspace_directory, workspace_fd,
                workspace_uid, workspace_gid, path_error)) {
            return jmx::response::error_from_text(path_error).encode();
        }

        exam_workspace_handler::UniqueFd file_fd;
        std::string basename;
        if (!exam_workspace_handler::open_workspace_relative(
                workspace_fd.get(), requested_path, file_fd, basename, path_error)) {
            return jmx::response::error_from_text(path_error).encode();
        }

        std::string code;
        if (!exam_workspace_handler::read_file_descriptor(file_fd.get(), code, path_error)) {
            return jmx::response::error_from_text(path_error).encode();
        }

        char buffer[HOST_NAME_MAX + 1];
        std::string pc_id {};

        if (gethostname(buffer, sizeof(buffer)) == 0) {
            pc_id = std::string(buffer);
        } else {
            return jmx::response::error(
                "Could not determine the PC hostname",
                "The daemon could not read this machine's hostname.").encode();
        }

        request["payload"]["student_id"] = sessionManager.get_student_id();
        request["payload"]["pc_id"] = pc_id;
        // The server only uses the filename to pick the wrapper language and
        // name the stored response. Sending the basename keeps workspace
        // layout out of the submission payload.
        request["payload"]["filename"] = basename;
        request["payload"]["code"] = code;

        exam_workspace_handler::UniqueFd serverFd;
        serverFd.reset(server::connectToServer());
        if (serverFd.get() < 0) {
            return jmx::response::error(
                "Could not connect to the exam server",
                "The server may be down or unreachable.\n"
                "Contact the exam administrator.").encode();
        }

        std::string raw_response {};
        try {
            if (!jmx::sendMessage(serverFd.get(), request.dump())) {
                return jmx::response::error(
                    "Could not send the submission",
                    "The connection was closed before the request was sent.").encode();
            }
            if (!jmx::recvMessage(serverFd.get(), raw_response)) {
                return jmx::response::error(
                    "No response from the exam server",
                    "The server closed the connection or sent an invalid reply.").encode();
            }
        } catch (const std::exception& e) {
            return jmx::response::error(
                "Could not submit the solution", e.what()).encode();
        }

        const nlohmann::json responseJson =
            nlohmann::json::parse(raw_response, nullptr, false);
        if (responseJson.is_discarded()) {
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server reply was not valid JSON.").encode();
        }
        if (responseJson.value("status", std::string{}) == "ERROR") {
            return jmx::response::error_from_text(
                responseJson.value("message", std::string{"The server rejected the submission."})).encode();
        }

        // Some judge failures (for example a system error) come back as a raw
        // result object without the usual status/payload wrapper. Report them
        // cleanly instead of crashing on a missing payload.
        if (!responseJson.contains("payload") ||
            !responseJson["payload"].is_object()) {
            if (responseJson.contains("verdict") &&
                responseJson["verdict"].is_string()) {
                auto response = jmx::response::error(
                    "The exam server could not judge this submission",
                    responseJson.value("details", std::string{"No further details were provided."}));
                response.heading = "SYSTEM ERROR";
                return response.encode();
            }
            return jmx::response::error(
                "Malformed response from the exam server",
                "The server did not return a submission result.").encode();
        }

        const nlohmann::json& result = responseJson["payload"];
        const std::string verdict = result.value("verdict", std::string{"UNKNOWN"});
        const std::string details =
            result.value("details", std::string{"No details were provided."});

        auto response = jmx::response::success("Submission judged");
        response.title = qid;
        response.heading = verdictHeading(verdict);
        response.tone = verdictTone(verdict);

        response.fields = {{"Score", formatScore(result)}};
        response.body = details;
        return response.encode();
    }
}
