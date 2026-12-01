#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace gms {

enum class ErrorCode : std::uint32_t {
    Ok = 0,
    InvalidArgument,
    NotFound,
    IoError,
    OutOfBounds,
    InvalidFormat,
    UnsupportedVersion,
    UnsupportedYYC,
    PlatformError,
    GraphicsError,
    AudioError,
    VmError,
    NotImplemented,
};

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    [[nodiscard]] bool ok() const noexcept {
        return code == ErrorCode::Ok;
    }

    static Error none() {
        return Error{ErrorCode::Ok, {}};
    }

    static Error make(ErrorCode code, std::string message) {
        return Error{code, std::move(message)};
    }
};

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)), error_(Error::none()) {}
    Result(Error error) : value_(std::nullopt), error_(std::move(error)) {}

    [[nodiscard]] bool ok() const noexcept {
        return value_.has_value() && error_.ok();
    }

    explicit operator bool() const noexcept {
        return ok();
    }

    [[nodiscard]] const T& value() const& {
        return *value_;
    }

    [[nodiscard]] T& value() & {
        return *value_;
    }

    [[nodiscard]] T&& value() && {
        return std::move(*value_);
    }

    [[nodiscard]] const Error& error() const noexcept {
        return error_;
    }

private:
    std::optional<T> value_;
    Error error_;
};

template <>
class Result<void> {
public:
    Result() : error_(Error::none()) {}
    Result(Error error) : error_(std::move(error)) {}

    static Result ok_result() {
        return Result();
    }

    [[nodiscard]] bool ok() const noexcept {
        return error_.ok();
    }

    explicit operator bool() const noexcept {
        return ok();
    }

    [[nodiscard]] const Error& error() const noexcept {
        return error_;
    }

private:
    Error error_;
};

using Status = Result<void>;

} // namespace gms
