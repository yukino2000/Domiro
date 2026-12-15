// SPDX-License-Identifier: MIT
#include "core/error/error_macros.h"
#include "core/string/print_string.h"
#include "core/string/ustring.h"

#include <cstdio>

namespace {
void log_error(const char *file, int line, const char *error, const char *message = "") {
    std::fprintf(stderr, "%s:%d: %s%s%s\n", file ? file : "Godot", line,
            error ? error : "", message && *message ? ": " : "", message ? message : "");
}
}

void print_error(const String &text) { std::fprintf(stderr, "%s\n", text.utf8().get_data()); }
bool is_print_verbose_enabled() { return false; }

void _err_print_error(const char *, const char *file, int line, const char *error, bool, ErrorHandlerType) {
    log_error(file, line, error);
}
void _err_print_error(const char *, const char *file, int line, const String &error, bool, ErrorHandlerType) {
    log_error(file, line, error.utf8().get_data());
}
void _err_print_error(const char *, const char *file, int line, const char *error, const char *message, bool, ErrorHandlerType) {
    log_error(file, line, error, message);
}
void _err_print_error(const char *, const char *file, int line, const String &error, const char *message, bool, ErrorHandlerType) {
    log_error(file, line, error.utf8().get_data(), message);
}
void _err_print_error(const char *, const char *file, int line, const char *error, const String &message, bool, ErrorHandlerType) {
    log_error(file, line, error, message.utf8().get_data());
}
void _err_print_error(const char *, const char *file, int line, const String &error, const String &message, bool, ErrorHandlerType) {
    log_error(file, line, error.utf8().get_data(), message.utf8().get_data());
}
void _err_print_index_error(const char *, const char *file, int line, int64_t index, int64_t size,
        const char *, const char *, const char *message, bool, bool) {
    std::fprintf(stderr, "%s:%d: index %lld out of bounds for size %lld: %s\n", file, line,
            static_cast<long long>(index), static_cast<long long>(size), message);
}
void _err_print_index_error(const char *function, const char *file, int line, int64_t index, int64_t size,
        const char *index_name, const char *size_name, const String &message, bool editor, bool fatal) {
    _err_print_index_error(function, file, line, index, size, index_name, size_name, message.utf8().get_data(), editor, fatal);
}
void _err_flush_stdout() { std::fflush(stdout); }
